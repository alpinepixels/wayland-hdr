/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VulkanLibplaceboRenderExecution.h"

#include "rendering/vulkan/VulkanGuiTargetPool.h"

namespace KODI::VIDEO::LIBPLACEBO
{
CVulkanLibplaceboRenderExecution::CVulkanLibplaceboRenderExecution(
    pl_gpu gpu,
    KODI::RENDERING::VULKAN::CVulkanLibplaceboRenderTargetPhysicalResource& target,
    KODI::RENDERING::VULKAN::VulkanCompletionAuthority& completion,
    KODI::RENDERING::VULKAN::VulkanQueueAuthority& queueAuthority,
    KODI::RENDERING::VULKAN::VulkanQueueCoordinate queue,
    GraphicsExecutionContextIdentity identity,
    uint64_t targetGeneration,
    VulkanLibplaceboRenderExecutionNativeApi api) noexcept
  : m_gpu(gpu),
    m_target(target),
    m_completion(completion),
    m_queueAuthority(queueAuthority),
    m_queue(queue),
    m_identity(identity),
    m_targetGeneration(targetGeneration),
    m_api(api)
{
}

CVulkanLibplaceboRenderExecution::~CVulkanLibplaceboRenderExecution()
{
  ContainAfterIssue(this, nullptr);
  if (m_semaphore != VK_NULL_HANDLE &&
      m_target.Ownership() !=
          KODI::RENDERING::VULKAN::VulkanLibplaceboPhysicalOwnership::NATIVE_HELD_PENDING_COMPLETION &&
      m_target.Ownership() != KODI::RENDERING::VULKAN::VulkanLibplaceboPhysicalOwnership::CONTAINED &&
      m_api.destroySemaphore != nullptr)
  {
    KODI::UTILS::FlightVideoSpan destroySpan{
        KODI::UTILS::FlightVideoStage::TIMELINE_SEMAPHORE_DESTROY, m_flightVideoIdentity};
    m_api.destroySemaphore(m_gpu, &m_semaphore);
    destroySpan.SetResult(1);
  }
}

bool CVulkanLibplaceboRenderExecution::Initialize() noexcept
{
  if (m_gpu == nullptr || !m_identity.IsValid() ||
      m_identity.backendType != GraphicsBackendType::VULKAN ||
      m_target.ExecutionContext() != m_identity ||
      m_target.TargetGeneration() != m_targetGeneration ||
      m_completion.ExecutionContext() != m_identity ||
      m_queueAuthority.ExecutionContext() != m_identity ||
      !m_queueAuthority.Contains(m_queue) || m_completion.QueueCoordinate() != m_queue ||
      m_api.createSemaphore == nullptr || m_api.destroySemaphore == nullptr ||
      m_api.flush == nullptr)
    return false;

  pl_vulkan_sem_params params{};
  params.type = VK_SEMAPHORE_TYPE_TIMELINE;
  params.initial_value = 0;
  m_semaphore = m_api.createSemaphore(m_gpu, &params);
  return m_semaphore != VK_NULL_HANDLE;
}

bool CVulkanLibplaceboRenderExecution::SetGuiReadAccess(
    KODI::RENDERING::VULKAN::VulkanGuiLibplaceboReadAccess* access) noexcept
{
  if (!access || !access->MatchesExecution(m_gpu, m_completion) || m_guiReadAccess ||
      m_releaseIssued || m_receiptValid || !IsInitialized())
    return false;
  m_guiReadAccess = access;
  return true;
}

bool CVulkanLibplaceboRenderExecution::ValidateComposition(
    void* context, pl_tex gui, pl_tex target) noexcept
{
  if (!context)
    return false;
  auto& self = *static_cast<CVulkanLibplaceboRenderExecution*>(context);
  self.m_compositionAdmitted = self.IsInitialized() && !self.m_releaseIssued &&
      !self.m_receiptValid && self.m_guiReadAccess &&
      self.m_guiReadAccess->MatchesExecution(self.m_gpu, self.m_completion) &&
      gui && target && self.m_guiReadAccess->Texture() == gui && self.m_target.Texture() == target;
  return self.m_compositionAdmitted;
}

bool CVulkanLibplaceboRenderExecution::Prepare(void* context, void** transaction) noexcept
{
  return context != nullptr && transaction != nullptr &&
         static_cast<CVulkanLibplaceboRenderExecution*>(context)->PrepareTransaction(transaction);
}

bool CVulkanLibplaceboRenderExecution::PrepareTransaction(void** transaction) noexcept
{
  *transaction = nullptr;
  if (!IsInitialized() || m_releaseIssued || m_receiptValid ||
      m_target.Ownership() != KODI::RENDERING::VULKAN::VulkanLibplaceboPhysicalOwnership::NATIVE_HELD ||
      m_target.ExecutionContext() != m_identity ||
      m_target.TargetGeneration() != m_targetGeneration || !m_queueAuthority.Contains(m_queue) ||
      m_completion.QueueCoordinate() != m_queue ||
      (m_guiReadAccess && (!m_compositionAdmitted || !m_guiReadAccess->IsValid() ||
                           !m_guiReadAccess->Texture())))
  {
    ContainAfterIssue(this, nullptr);
    return false;
  }

  m_compositionAdmitted = false;
  if (!m_target.ReleaseToLibplacebo(m_identity, m_targetGeneration, m_target.ImageGeneration()))
  {
    ContainAfterIssue(this, nullptr);
    return false;
  }
  m_releaseIssued = true;
  *transaction = this;
  return true;
}

bool CVulkanLibplaceboRenderExecution::Finalize(
    void* context, void* transaction, bool submitted,
    const LibplaceboRenderExecutionRequest& request) noexcept
{
  return context != nullptr && transaction == context &&
         static_cast<CVulkanLibplaceboRenderExecution*>(context)->FinalizeTransaction(transaction,
                                                                                        submitted,
                                                                                        request);
}

bool CVulkanLibplaceboRenderExecution::FinalizeTransaction(
    void*, bool, const LibplaceboRenderExecutionRequest& request) noexcept
{
  if (!m_releaseIssued || !IsInitialized())
  {
    Contain();
    return false;
  }

  auto flightIdentity = m_flightVideoIdentity;
  if (flightIdentity)
    flightIdentity->workGeneration = request.authority.work.workGeneration;
  KODI::UTILS::FlightVideoSpan flushSpan{
      KODI::UTILS::FlightVideoStage::PL_GPU_FLUSH, flightIdentity};
  m_api.flush(m_gpu);
  flushSpan.SetResult(1);
  flushSpan.Finish();
  if (m_semaphoreValue == UINT64_MAX)
  {
    Contain();
    return false;
  }
  const uint64_t value = ++m_semaphoreValue;
  VkImageLayout layout{};
  KODI::UTILS::FlightVideoSpan targetHoldSpan{
      KODI::UTILS::FlightVideoStage::TARGET_HOLD_AFTER_FLUSH, flightIdentity};
  if (!m_target.HoldFromLibplacebo(m_identity, m_targetGeneration,
                                   m_target.ImageGeneration(), m_semaphore, value, layout))
  {
    targetHoldSpan.SetResult(0);
    targetHoldSpan.Finish();
    Contain();
    return false;
  }
  targetHoldSpan.SetResult(1);
  targetHoldSpan.Finish();
  if (m_guiReadAccess && !m_guiReadAccess->ReturnToNative())
  {
    Contain();
    return false;
  }
  if (flightIdentity)
  {
    auto facts = flightIdentity->Facts();
    // For LIBPLACEBO_SIGNAL_BOUND only, fact 11 is the exact timeline semaphore value.
    facts[11] = value;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VIDEO_PRODUCER,
        KODI::UTILS::FlightEvent::STATE, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightVideoStage::LIBPLACEBO_SIGNAL_BOUND), facts);
    // Keep the renderer work generation in its canonical fact position too;
    // the companion token event above uses fact 11 for the semaphore value.
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VIDEO_PRODUCER, KODI::UTILS::FlightEvent::STATE, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightVideoStage::LIBPLACEBO_WORK_SIGNAL_BINDING),
        flightIdentity->Facts());
  }

  if (request.postRenderReceipt == nullptr || !request.authority.work.IsValid())
  {
    Contain();
    return false;
  }
  m_receiptWork = request.authority.work;
  m_receiptValid = true;
  m_guiReadWork = m_guiReadAccess ? std::optional{request.authority.work} : std::nullopt;
  *request.postRenderReceipt = {this, ValidateReceipt, CompleteReceipt,
                                AcceptNativeCompletion, ContainAfterIssue};
  m_releaseIssued = false;
  return true;
}

bool CVulkanLibplaceboRenderExecution::ValidateReceipt(
    void* context, const RendererCompletionReservation& reservation) noexcept
{
  return context != nullptr &&
         static_cast<CVulkanLibplaceboRenderExecution*>(context)->ValidateReceiptFor(reservation);
}

void CVulkanLibplaceboRenderExecution::CompleteReceipt(void* context) noexcept
{
  if (context != nullptr)
    static_cast<CVulkanLibplaceboRenderExecution*>(context)->CompleteReceiptFor();
}

bool CVulkanLibplaceboRenderExecution::AcceptNativeCompletion(
    void* context,
    const RendererCompletionReservation& reservation,
    const void* acceptedProof) noexcept
{
  if (!context)
    return false;
  auto& self = *static_cast<CVulkanLibplaceboRenderExecution*>(context);
  if (!self.m_guiReadAccess)
    return true;
  if (!acceptedProof || !self.m_guiReadWork || !reservation.IsValid() ||
      reservation.key.kind != RendererCompletionWorkKind::RENDER ||
      reservation.key.renderWork != *self.m_guiReadWork ||
      reservation.executionContext != self.m_identity)
  {
    ContainAfterIssue(context, acceptedProof);
    return false;
  }
  const auto& dependency =
      *static_cast<const KODI::RENDERING::VULKAN::VulkanGpuCompletionDependency*>(acceptedProof);
  const auto status = self.m_guiReadAccess->BindAcceptedCompletion(dependency.Token(), dependency);
  self.m_guiReadAccess = nullptr;
  self.m_guiReadWork.reset();
  return status == KODI::RENDERING::VULKAN::VulkanGuiTargetPoolStatus::ACQUIRED;
}

void CVulkanLibplaceboRenderExecution::ContainAfterIssue(
    void* context, const void* acceptedProof) noexcept
{
  if (!context)
    return;
  auto& self = *static_cast<CVulkanLibplaceboRenderExecution*>(context);
  if (self.m_guiReadAccess)
  {
    if (acceptedProof)
    {
      const auto& dependency =
          *static_cast<const KODI::RENDERING::VULKAN::VulkanGpuCompletionDependency*>(
              acceptedProof);
      self.m_guiReadAccess->ContainWithCompletion(dependency);
    }
    else
      self.m_guiReadAccess->ContainWithoutCompletion();
    self.m_guiReadAccess = nullptr;
  }
  self.m_guiReadWork.reset();
}

void CVulkanLibplaceboRenderExecution::CompleteReceiptFor() noexcept
{
  m_target.MarkCompletion();
}

bool CVulkanLibplaceboRenderExecution::ValidateReceiptFor(
    const RendererCompletionReservation& reservation) noexcept
{
  if (!m_receiptValid || !m_receiptWork || !reservation.IsValid() ||
      reservation.key.kind != RendererCompletionWorkKind::RENDER ||
      reservation.key.renderWork != *m_receiptWork || reservation.executionContext != m_identity ||
      !m_queueAuthority.Contains(m_queue) || m_completion.QueueCoordinate() != m_queue ||
      m_target.ExecutionContext() != m_identity || m_target.TargetGeneration() != m_targetGeneration ||
      m_target.Ownership() !=
          KODI::RENDERING::VULKAN::VulkanLibplaceboPhysicalOwnership::NATIVE_HELD_PENDING_COMPLETION ||
      m_target.Layout() == VK_IMAGE_LAYOUT_UNDEFINED)
    return false;

  m_receiptValid = false;
  m_receiptWork.reset();
  return true;
}

void CVulkanLibplaceboRenderExecution::Contain() noexcept
{
  ContainAfterIssue(this, nullptr);
  m_target.Contain();
  m_releaseIssued = false;
}
} // namespace KODI::VIDEO::LIBPLACEBO

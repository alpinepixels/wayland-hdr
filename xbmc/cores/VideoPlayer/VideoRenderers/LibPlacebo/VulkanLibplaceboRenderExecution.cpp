/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VulkanLibplaceboRenderExecution.h"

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
  if (m_semaphore != VK_NULL_HANDLE &&
      m_target.Ownership() !=
          KODI::RENDERING::VULKAN::VulkanLibplaceboPhysicalOwnership::NATIVE_HELD_PENDING_COMPLETION &&
      m_target.Ownership() != KODI::RENDERING::VULKAN::VulkanLibplaceboPhysicalOwnership::CONTAINED &&
      m_api.destroySemaphore != nullptr)
    m_api.destroySemaphore(m_gpu, &m_semaphore);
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
      m_completion.QueueCoordinate() != m_queue)
    return false;

  if (!m_target.ReleaseToLibplacebo(m_identity, m_targetGeneration, m_target.ImageGeneration()))
    return false;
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

  m_api.flush(m_gpu);
  if (m_semaphoreValue == UINT64_MAX)
  {
    Contain();
    return false;
  }
  const uint64_t value = ++m_semaphoreValue;
  VkImageLayout layout{};
  if (!m_target.HoldFromLibplacebo(m_identity, m_targetGeneration,
                                   m_target.ImageGeneration(), m_semaphore, value, layout))
  {
    Contain();
    return false;
  }

  if (request.postRenderReceipt == nullptr || !request.authority.work.IsValid())
  {
    Contain();
    return false;
  }
  m_receiptWork = request.authority.work;
  m_receiptValid = true;
  *request.postRenderReceipt = {this, ValidateReceipt, CompleteReceipt};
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
  m_target.Contain();
  m_releaseIssued = false;
}
} // namespace KODI::VIDEO::LIBPLACEBO

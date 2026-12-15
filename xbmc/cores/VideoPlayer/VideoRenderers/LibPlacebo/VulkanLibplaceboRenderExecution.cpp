/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VulkanLibplaceboRenderExecution.h"

#include "rendering/vulkan/VulkanGuiTargetPool.h"
#include "rendering/vulkan/VulkanLibplaceboBackend.h"
#include "rendering/vulkan/VulkanOutputTargetPool.h"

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

using namespace KODI::RENDERING::VULKAN;

CVulkanLibplaceboOutputRenderExecution::CVulkanLibplaceboOutputRenderExecution(
    VulkanLibplaceboBackend& backend, VulkanCompletionAuthority& completion,
    VulkanOutputTargetLease& output, VulkanGuiLibplaceboReadAccess& gui, pl_tex texture) noexcept
  : m_backend(backend), m_completion(completion), m_output(&output), m_gui(gui), m_texture(texture)
{
}

CVulkanLibplaceboOutputRenderExecution::CVulkanLibplaceboOutputRenderExecution(
    VulkanLibplaceboBackend& backend, VulkanCompletionAuthority& completion,
    VulkanWaylandFrameLifecycle& lifecycle, VulkanWaylandSwapchain& swapchain,
    const VulkanWaylandDirectWriteTarget& direct,
    VulkanGuiLibplaceboReadAccess& gui, pl_tex texture) noexcept
  : m_backend(backend), m_completion(completion), m_lifecycle(&lifecycle), m_swapchain(&swapchain),
    m_direct(direct), m_gui(gui), m_texture(texture)
{
}

uint64_t CVulkanLibplaceboOutputRenderExecution::TargetGeneration() const noexcept
{
  // WSI image identity is only the render-core target identity. Exact acquisition
  // identity is separately checked against the lifecycle at every handoff boundary.
  return m_direct ? m_direct->acquired.imageGeneration : m_output->Handle().targetGeneration;
}

bool CVulkanLibplaceboOutputRenderExecution::MatchesDirectClaim() const noexcept
{
  return m_direct && m_lifecycle && m_swapchain &&
      m_backend.ExecutionContext() == m_completion.ExecutionContext() &&
      m_lifecycle->MatchesDirectWriteTarget(*m_swapchain, *m_direct, m_completion, m_direct->ownershipReturn);
}

bool CVulkanLibplaceboOutputRenderExecution::MatchesOutputWrite(pl_tex texture) const noexcept
{
  if (m_output)
    return m_output->MatchesLibplaceboWrite(m_backend, m_completion, texture);
  if (!MatchesDirectClaim() || !texture || texture != m_texture || m_directReleased ||
      m_backend.DirectImageTexture(*m_swapchain, *m_direct) != texture)
    return false;
  // Validate the exact claimed WSI storage, not a fixed FP16 assumption.
  const auto storage = m_direct->format == VK_FORMAT_R16G16B16A16_SFLOAT
                           ? LibplaceboRenderTargetFormat::FLOAT_RGBA_16
                       : m_direct->format == VK_FORMAT_A2B10G10R10_UNORM_PACK32
                           ? LibplaceboRenderTargetFormat::UNORM_A2B10G10R10
                           : LibplaceboRenderTargetFormat::NONE;
  if (storage == LibplaceboRenderTargetFormat::NONE ||
      !IsLibplaceboRenderTargetTextureCompatible(storage, texture))
    return false;
  VkFormat format{};
  VkImageUsageFlags usage{};
  return pl_vulkan_unwrap(m_backend.Gpu(), texture, &format, &usage) == m_direct->image &&
      format == m_direct->format && usage == m_direct->usage &&
      texture->params.w == static_cast<int>(m_direct->extent.width) &&
      texture->params.h == static_cast<int>(m_direct->extent.height);
}

bool CVulkanLibplaceboOutputRenderExecution::ReturnOutputWrite() noexcept
{
  if (m_output)
    return m_output->ReturnLibplaceboWrite();
  if (!MatchesDirectClaim() || !m_directReleased || m_directReturned)
    return false;
  m_directReturned = m_backend.HoldDirectImage(*m_swapchain, *m_direct);
  return m_directReturned;
}

std::optional<VulkanCompletionWait> CVulkanLibplaceboOutputRenderExecution::ReturnedOutputWait() const noexcept
{
  if (m_output)
    return m_output->ReturnedLibplaceboWriteWait(m_completion);
  if (m_directReturned && MatchesDirectClaim())
    return m_direct->ownershipReturn;
  return std::nullopt;
}

void CVulkanLibplaceboOutputRenderExecution::ContainOutput() noexcept
{
  if (m_output && m_output->IsValid())
    static_cast<void>(m_output->ContainAfterIssue());
  else if (m_direct && m_lifecycle && m_swapchain)
    m_lifecycle->ContainDirectWrite(*m_swapchain, *m_direct, m_completion, m_direct->ownershipReturn);
}

CVulkanLibplaceboOutputRenderExecution::~CVulkanLibplaceboOutputRenderExecution()
{
  Contain(this, nullptr);
}

bool CVulkanLibplaceboOutputRenderExecution::ValidateTarget(
    void* context, const LibplaceboRenderTargetIdentity& target) noexcept
{
  if (!context)
    return false;
  const auto& self = *static_cast<CVulkanLibplaceboOutputRenderExecution*>(context);
  return !self.m_done && (self.m_output ? self.m_output->IsValid() : self.MatchesDirectClaim()) &&
         target.executionContext == self.m_completion.ExecutionContext() &&
         target.targetGeneration == self.TargetGeneration();
}

bool CVulkanLibplaceboOutputRenderExecution::ValidateComposition(void* context, pl_tex gui,
                                                                pl_tex target) noexcept
{
  if (!context)
    return false;
  auto& self = *static_cast<CVulkanLibplaceboOutputRenderExecution*>(context);
  self.m_admitted = !self.m_done && !self.m_prepared && !self.m_work &&
      target == self.m_texture && gui && gui == self.m_gui.Texture() && gui != target &&
      self.m_gui.MatchesExecution(self.m_backend.Gpu(), self.m_completion) &&
      self.MatchesOutputWrite(target);
  return self.m_admitted;
}

bool CVulkanLibplaceboOutputRenderExecution::Prepare(void* context, void** transaction) noexcept
{
  if (!context || !transaction)
    return false;
  auto& self = *static_cast<CVulkanLibplaceboOutputRenderExecution*>(context);
  *transaction = nullptr;
  if (!self.m_admitted || self.m_done || self.m_prepared ||
      !self.m_gui.MatchesExecution(self.m_backend.Gpu(), self.m_completion) ||
      !self.MatchesOutputWrite(self.m_texture))
    return false;
  if (self.m_direct)
  {
    if (!self.m_lifecycle->BeginDirectWriteProducer(*self.m_swapchain, *self.m_direct,
                                                     self.m_completion, self.m_direct->ownershipReturn))
      return false;
    // The wrapper is native-held until the shared core admits this exact render.
    if (!self.m_backend.ReleaseDirectImage(*self.m_swapchain, *self.m_direct))
    {
      Contain(context, nullptr);
      return false;
    }
    self.m_directReleased = true;
  }
  self.m_prepared = true;
  *transaction = context;
  return true;
}

bool CVulkanLibplaceboOutputRenderExecution::Finalize(
    void* context, void* transaction, bool submitted, const LibplaceboRenderExecutionRequest& request) noexcept
{
  if (!context || transaction != context)
    return false;
  auto& self = *static_cast<CVulkanLibplaceboOutputRenderExecution*>(context);
  if (!self.m_prepared || self.m_done || self.m_work || !request.postRenderReceipt ||
      !request.authority.work.IsValid() ||
      request.authority.target.executionContext != self.m_completion.ExecutionContext() ||
      request.authority.target.targetGeneration != self.TargetGeneration())
  {
    Contain(context, nullptr);
    return false;
  }
  // Even when render returns false, both access owners must be returned or contained.
  self.m_directRenderSucceeded = submitted;
  const bool outputReturned = self.ReturnOutputWrite();
  const bool guiReturned = self.m_gui.ReturnToNative();
  const auto outputWait = self.ReturnedOutputWait();
  const auto guiWait = self.m_gui.ReturnedOwnershipWait(self.m_completion);
  if (!outputReturned || !guiReturned || !outputWait || !guiWait ||
      outputWait->semaphore == guiWait->semaphore)
  {
    Contain(context, nullptr);
    return false;
  }
  if (self.m_direct)
    pl_gpu_flush(self.m_backend.Gpu());
  self.m_waits = {*outputWait, *guiWait};
  self.m_work = request.authority.work;
  *request.postRenderReceipt = {context, ValidateReceipt, nullptr, Accept, Contain, NativeWaits};
  return true;
}

bool CVulkanLibplaceboOutputRenderExecution::ValidateReceipt(
    void* context, const RendererCompletionReservation& reservation) noexcept
{
  if (!context)
    return false;
  auto& self = *static_cast<CVulkanLibplaceboOutputRenderExecution*>(context);
  if (self.m_done || self.m_receiptValidated || !self.m_work || !reservation.IsValid() ||
      reservation.key.kind != RendererCompletionWorkKind::RENDER ||
      reservation.key.renderWork != *self.m_work ||
      reservation.executionContext != self.m_completion.ExecutionContext() ||
      self.ReturnedOutputWait() != std::optional{self.m_waits[0]} ||
      self.m_gui.ReturnedOwnershipWait(self.m_completion) != std::optional{self.m_waits[1]})
    return false;
  self.m_receiptValidated = true;
  return true;
}

bool CVulkanLibplaceboOutputRenderExecution::NativeWaits(void* context, void* nativeWaits) noexcept
{
  if (!context || !nativeWaits)
    return false;
  auto& self = *static_cast<CVulkanLibplaceboOutputRenderExecution*>(context);
  if (!self.m_receiptValidated || self.m_done)
    return false;
  *static_cast<VulkanCompletionWaits*>(nativeWaits) = self.m_waits;
  return true;
}

bool CVulkanLibplaceboOutputRenderExecution::Accept(
    void* context, const RendererCompletionReservation& reservation, const void* proof) noexcept
{
  if (!context)
    return false;
  auto& self = *static_cast<CVulkanLibplaceboOutputRenderExecution*>(context);
  if (!self.m_receiptValidated || self.m_done || !self.m_work || !proof ||
      reservation.key.renderWork != *self.m_work ||
      reservation.executionContext != self.m_completion.ExecutionContext())
    return false;
  const auto& dependency = *static_cast<const VulkanGpuCompletionDependency*>(proof);
  if (!dependency.WaitsFor(self.m_waits[0]) || !dependency.WaitsFor(self.m_waits[1]))
    return false;
  const auto guiStatus = self.m_gui.BindAcceptedCompletion(dependency.Token(), dependency);
  const bool outputAccepted = self.m_output
      ? self.m_output->BindLibplaceboWriteCompletion(dependency) == VulkanOutputTargetPoolStatus::PENDING
      : self.ReturnedOutputWait() == std::optional{self.m_waits[0]} &&
        self.m_lifecycle->AcceptDirectWriteProducerCompletion(*self.m_swapchain, *self.m_direct,
            self.m_completion, self.m_direct->ownershipReturn, dependency);
  // Binding a returned image proves resource completion, not content validity.
  // A failed render must stay non-presentable, but the WSI owner can settle it
  // from the accepted marker even if the producer never exports a receipt.
  const bool success = guiStatus == VulkanGuiTargetPoolStatus::ACQUIRED && outputAccepted &&
                       (!self.m_direct || self.m_directRenderSucceeded);
  if (!success)
    self.ContainOutput();
  self.m_done = true;
  return success;
}

void CVulkanLibplaceboOutputRenderExecution::Contain(void* context, const void* proof) noexcept
{
  if (!context)
    return;
  auto& self = *static_cast<CVulkanLibplaceboOutputRenderExecution*>(context);
  if (self.m_done)
    return;
  // Only use a witness covering both holds; a foreign/older marker cannot retire the GUI.
  const auto* dependency = static_cast<const VulkanGpuCompletionDependency*>(proof);
  if (dependency && dependency->WaitsFor(self.m_waits[0]) && dependency->WaitsFor(self.m_waits[1]) &&
      dependency->Token().executionContext == self.m_completion.ExecutionContext() &&
      dependency->Token().semaphore == self.m_completion.Semaphore() &&
      dependency->Token().queue == self.m_completion.QueueCoordinate())
    self.m_gui.ContainWithCompletion(*dependency);
  else
    self.m_gui.ContainWithoutCompletion();
  self.ContainOutput();
  self.m_done = true;
}
} // namespace KODI::VIDEO::LIBPLACEBO

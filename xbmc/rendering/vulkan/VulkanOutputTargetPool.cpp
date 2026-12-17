#include "VulkanOutputTargetPool.h"

#include "VulkanLibplaceboBackend.h"

#include "utils/FlightRecorder.h"

#include <algorithm>
#include <atomic>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
bool IsVulkanOutputTargetFormat(VkFormat format) noexcept
{
  return IsVulkanSdrOutputTargetFormat(format) ||
         format == VK_FORMAT_R16G16B16A16_SFLOAT ||
         format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ||
         format == VK_FORMAT_A2R10G10B10_UNORM_PACK32;
}

bool IsVulkanSdrOutputTargetFormat(VkFormat format) noexcept
{
  return format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_R8G8B8A8_UNORM;
}

namespace
{
std::atomic<uint64_t> g_nextOutputTargetGeneration{1};

uint64_t NextGeneration()
{
  const auto value = g_nextOutputTargetGeneration.fetch_add(1, std::memory_order_relaxed);
  return value == 0 ? g_nextOutputTargetGeneration.fetch_add(1, std::memory_order_relaxed) : value;
}

bool ValidToken(const VulkanCompletionToken& token,
                const VulkanCompletionAuthority& completion,
                const GraphicsExecutionContextIdentity& identity)
{
  return token.IsValid() && token.executionContext == identity &&
         token.executionContext == completion.ExecutionContext() &&
         token.queue == completion.QueueCoordinate() && token.semaphore == completion.Semaphore() &&
         token.timelineValue != 0;
}
} // namespace

VulkanOutputTargetLease::VulkanOutputTargetLease(VulkanOutputTargetPool* pool,
                                                 VulkanOutputTargetHandle handle,
                                                 VulkanOutputTargetView view) noexcept
  : m_pool(pool), m_handle(handle), m_view(view), m_active(true)
{
}

VulkanOutputTargetLease::~VulkanOutputTargetLease()
{
  if (m_pool && m_active)
    m_pool->AbandonLease(*this);
}

VulkanOutputTargetLease::VulkanOutputTargetLease(VulkanOutputTargetLease&& other) noexcept
  : m_pool(std::exchange(other.m_pool, nullptr)),
    m_handle(other.m_handle),
    m_view(other.m_view),
    m_active(std::exchange(other.m_active, false))
{
}

VulkanOutputTargetLease& VulkanOutputTargetLease::operator=(VulkanOutputTargetLease&& other) noexcept
{
  if (this != &other)
  {
    if (m_pool && m_active)
      m_pool->AbandonLease(*this);
    m_pool = std::exchange(other.m_pool, nullptr);
    m_handle = other.m_handle;
    m_view = other.m_view;
    m_active = std::exchange(other.m_active, false);
  }
  return *this;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetLease::MarkSubmitted(
    const VulkanCompletionToken& token) noexcept
{
  return m_pool ? m_pool->MarkSubmitted(*this, token)
                : VulkanOutputTargetPoolStatus::INVALID_HANDLE;
}

std::optional<VulkanOutputExternalWriteView> VulkanOutputTargetLease::ObserveExternalWriteTarget()
    const noexcept
{
  return m_pool ? m_pool->ObserveExternalWriteTarget(*this) : std::nullopt;
}

bool VulkanOutputTargetLease::BeginExternalWrite() noexcept
{
  return m_pool && m_pool->BeginExternalWrite(*this);
}

const pl_tex_t* VulkanOutputTargetLease::BeginLibplaceboWrite(
    VulkanLibplaceboBackend& backend) noexcept
{
  return m_pool ? m_pool->BeginLibplaceboWrite(*this, backend) : nullptr;
}

bool VulkanOutputTargetLease::MatchesLibplaceboWrite(
    const VulkanLibplaceboBackend& backend, const VulkanCompletionAuthority& completion,
    const pl_tex_t* texture) const noexcept
{
  return m_pool && m_pool->MatchesLibplaceboWrite(*this, backend, completion, texture);
}

bool VulkanOutputTargetLease::ReturnLibplaceboWrite() noexcept
{
  return m_pool && m_pool->ReturnLibplaceboWrite(*this);
}

std::optional<VulkanCompletionWait> VulkanOutputTargetLease::ReturnedLibplaceboWriteWait(
    const VulkanCompletionAuthority& completion) const noexcept
{
  return m_pool ? m_pool->ReturnedLibplaceboWriteWait(*this, completion) : std::nullopt;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetLease::BindLibplaceboWriteCompletion(
    const VulkanGpuCompletionDependency& dependency) noexcept
{
  return m_pool ? m_pool->BindLibplaceboWriteCompletion(*this, dependency)
                : VulkanOutputTargetPoolStatus::INVALID_HANDLE;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetLease::FinishLibplaceboWrite() noexcept
{
  return m_pool ? m_pool->FinishLibplaceboWrite(*this)
                : VulkanOutputTargetPoolStatus::INVALID_HANDLE;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetLease::MarkExternalWriteSubmitted(
    const VulkanGpuCompletionDependency& dependency) noexcept
{
  return m_pool ? m_pool->MarkExternalWriteSubmitted(*this, dependency)
                : VulkanOutputTargetPoolStatus::INVALID_HANDLE;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetLease::MarkSubmitted(
    const VulkanGpuCompletionDependency& acceptedProducer, VkImageLayout finalLayout) noexcept
{
  return m_pool ? m_pool->MarkSubmitted(*this, acceptedProducer, finalLayout)
                : VulkanOutputTargetPoolStatus::INVALID_HANDLE;
}

bool VulkanOutputTargetLease::ReserveDependentRead(
    const VulkanGpuCompletionDependency& producer) noexcept
{
  return m_pool && m_pool->ReserveDependentRead(*this, producer);
}

bool VulkanOutputTargetLease::RecordDependentReadLayoutBarrier(
    const VulkanCommandRecording& recording, VkImageLayout oldLayout,
    VkImageLayout newLayout) noexcept
{
  return m_pool && m_pool->RecordDependentReadLayoutBarrier(*this, recording, oldLayout,
                                                           newLayout);
}

bool VulkanOutputTargetLease::CancelUnsubmittedDependentRead() noexcept
{
  return m_pool && m_pool->CancelUnsubmittedDependentRead(*this);
}

VulkanOutputTargetPoolStatus VulkanOutputTargetLease::MarkDependentReadSubmitted(
    const VulkanAcceptedTransferContinuation& accepted) noexcept
{
  return m_pool ? m_pool->MarkDependentReadSubmitted(*this, accepted)
                : VulkanOutputTargetPoolStatus::INVALID_HANDLE;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetLease::ContainAfterIssue() noexcept
{
  return m_pool ? m_pool->ContainAfterIssue(*this)
                : VulkanOutputTargetPoolStatus::INVALID_HANDLE;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetLease::ReleaseAcquired() noexcept
{
  return m_pool ? m_pool->ReleaseAcquired(*this) : VulkanOutputTargetPoolStatus::INVALID_HANDLE;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetLease::RetireComplete() noexcept
{
  return m_pool ? m_pool->RetireComplete(*this) : VulkanOutputTargetPoolStatus::INVALID_HANDLE;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetLease::MarkCompletedReadSubmitted(
    const VulkanCompletionToken& token) noexcept
{
  return m_pool ? m_pool->MarkCompletedReadSubmitted(*this, token)
                : VulkanOutputTargetPoolStatus::INVALID_HANDLE;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetLease::Poll() noexcept
{
  if (!IsValid() || !m_pool->IsExactHandleCurrent(m_handle))
    return VulkanOutputTargetPoolStatus::INVALID_HANDLE;
  // The pool may already have observed this exact lease's completion independently.
  // This does not retire the lease or authorize a different target generation.
  const auto result = m_pool->State(m_handle.slot) == VulkanOutputTargetState::COMPLETE
                          ? VulkanOutputTargetPoolStatus::COMPLETE
                          : m_pool->Poll(m_handle);
  if (result == VulkanOutputTargetPoolStatus::COMPLETE)
  {
    // An external producer's layout is committed by the pool on exact completion.
    // Refresh even if the pool observed that marker before this lease did.
    const auto* target = m_pool->Find(m_handle);
    if (!target)
      return VulkanOutputTargetPoolStatus::INVALID_HANDLE;
    if (target->externalWriteCompleted)
      m_view = target->view;
  }
  return result;
}

bool VulkanOutputTargetLease::HasCompletedLibplaceboWrite(
    const VulkanCompletionToken& token) const noexcept
{
  if (!IsValid() || !token.IsValid())
    return false;
  const auto* target = m_pool->Find(m_handle);
  return target && target->state == VulkanOutputTargetState::COMPLETE &&
         target->externalWriteCompleted && target->completedLibplaceboWrite == token &&
         target->view.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

bool VulkanOutputTargetLease::RecordLayoutBarrier(VkCommandBuffer commandBuffer,
                                                  VkImageLayout oldLayout,
                                                  VkImageLayout newLayout) noexcept
{
  return m_pool && m_pool->RecordLayoutBarrier(*this, commandBuffer, oldLayout, newLayout);
}

bool VulkanOutputTargetLease::CommitLayout(VkImageLayout expectedOld,
                                           VkImageLayout newLayout) noexcept
{
  return m_pool && m_pool->CommitLayout(*this, expectedOld, newLayout);
}

bool VulkanOutputTargetLease::RecordCompletedReadLayoutBarrier(VkCommandBuffer commandBuffer,
                                                               VkImageLayout oldLayout,
                                                               VkImageLayout newLayout) noexcept
{
  return m_pool && m_pool->RecordCompletedReadLayoutBarrier(*this, commandBuffer, oldLayout,
                                                              newLayout);
}

bool VulkanOutputTargetLease::CommitCompletedReadLayout(VkImageLayout expectedOld,
                                                        VkImageLayout newLayout) noexcept
{
  return m_pool && m_pool->CommitCompletedReadLayout(*this, expectedOld, newLayout);
}

VulkanOutputTargetPool::VulkanOutputTargetPool(
    std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets,
    VulkanCompletionAuthority& completion,
    GraphicsExecutionContextIdentity executionContext,
    VkExtent2D extent,
    VkFormat format,
    uint64_t poolGeneration)
  : m_completion(&completion),
    m_executionContext(executionContext),
    m_extent(extent),
    m_format(format),
    m_poolGeneration(poolGeneration)
{
  if (!m_executionContext.IsValid() || m_poolGeneration == 0 || m_extent.width == 0 ||
      m_extent.height == 0 || !IsVulkanOutputTargetFormat(m_format) ||
      m_completion->ExecutionContext() != m_executionContext || targets.empty())
    return;

  m_targets.reserve(targets.size());
  for (auto& target : targets)
  {
    if (!target || target->State() != VulkanOffscreenTargetState::READY ||
        target->ExecutionContext() != m_executionContext || target->Image() == nullptr ||
        !target->Image()->IsValid() || target->Image()->Format() != m_format ||
        (target->Image()->Usage() & VULKAN_OUTPUT_TARGET_REQUIRED_USAGE) !=
            VULKAN_OUTPUT_TARGET_REQUIRED_USAGE ||
        target->Image()->Extent().width != m_extent.width ||
        target->Image()->Extent().height != m_extent.height ||
        target->Image()->Layout() != VK_IMAGE_LAYOUT_UNDEFINED)
    {
      m_targets.clear();
      return;
    }

    Target entry;
    entry.target = std::make_unique<VulkanOutputTarget>(std::move(target));
    entry.handle = {m_poolGeneration, m_targets.size(), 1, NextGeneration(),
                    entry.target->Resource()->ImageGeneration(), m_executionContext};
    entry.view = {entry.target->Resource()->Image()->Image(), entry.target->Resource()->Image()->View(), m_format,
                  m_extent, VK_IMAGE_LAYOUT_UNDEFINED, entry.handle};
    m_targets.emplace_back(std::move(entry));
  }
  m_valid = !m_targets.empty();
}

VulkanOutputTargetPool::~VulkanOutputTargetPool()
{
  for (auto& target : m_targets)
  {
    if (target.state == VulkanOutputTargetState::PENDING ||
        target.state == VulkanOutputTargetState::ACQUIRED ||
        target.state == VulkanOutputTargetState::EXTERNAL_WRITE)
    {
      Contain(target);
    }
  }
}

bool VulkanOutputTargetPool::HasFreeTarget() const noexcept
{
  if (!m_valid || m_libplaceboRetiring)
    return false;
  if (std::any_of(m_targets.begin(), m_targets.end(), [](const Target& target) {
        return target.state == VulkanOutputTargetState::FREE;
      }))
  {
    m_noFreeTargetsReported = false;
    return true;
  }
  if (!m_noFreeTargetsReported)
  {
    for (const auto& target : m_targets)
      RecordSlotTransition(target, target.state, target.state,
                           VulkanOutputTargetPoolStatus::NO_TARGET_AVAILABLE, 2);
    m_noFreeTargetsReported = true;
  }
  return false;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetPool::Acquire(
    VulkanOutputTargetLease& lease) noexcept
{
  lease = {};
  if (!m_valid || m_libplaceboRetiring)
    return VulkanOutputTargetPoolStatus::INVALID_POOL;
  for (auto& target : m_targets)
  {
    if (target.state != VulkanOutputTargetState::FREE)
      continue;
    const auto before = target.state;
    target.state = VulkanOutputTargetState::ACQUIRED;
    target.view.layout = target.target->Resource()->Image()->Layout();
    target.queuedProducerLayout = target.view.layout;
    lease = VulkanOutputTargetLease{this, target.handle, target.view};
    RecordSlotTransition(target, before, target.state,
                         VulkanOutputTargetPoolStatus::ACQUIRED, 1);
    m_noFreeTargetsReported = false;
    return VulkanOutputTargetPoolStatus::ACQUIRED;
  }
  static_cast<void>(HasFreeTarget());
  return VulkanOutputTargetPoolStatus::NO_TARGET_AVAILABLE;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetPool::MarkSubmitted(
    VulkanOutputTargetLease& lease, const VulkanCompletionToken& token) noexcept
{
  auto* target = Find(lease.m_handle);
  if (!target || !lease.m_active || target->state != VulkanOutputTargetState::ACQUIRED)
    return VulkanOutputTargetPoolStatus::INVALID_HANDLE;
  if (!ValidToken(token, *m_completion, m_executionContext))
    return VulkanOutputTargetPoolStatus::INVALID_MARKER;
  target->token = token;
  const auto before = target->state;
  target->state = VulkanOutputTargetState::PENDING;
  RecordSlotTransition(*target, before, target->state,
                       VulkanOutputTargetPoolStatus::PENDING, 3);
  return VulkanOutputTargetPoolStatus::PENDING;
}

std::optional<VulkanOutputExternalWriteView> VulkanOutputTargetPool::ObserveExternalWriteTarget(
    const VulkanOutputTargetLease& lease) const noexcept
{
  const auto* target = Find(lease.m_handle);
  if (!m_valid || m_libplaceboRetiring || lease.m_pool != this || !lease.m_active || !target ||
      target->state != VulkanOutputTargetState::ACQUIRED || !target->target ||
      !target->target->IsValid() || !target->view.IsValid() ||
      target->view.handle != lease.m_handle || target->token.IsValid())
    return std::nullopt;
  const auto* image = target->target->Resource()->Image();
  constexpr auto required = VULKAN_OUTPUT_TARGET_REQUIRED_USAGE | VK_IMAGE_USAGE_SAMPLED_BIT;
  if (!image || (image->Usage() & required) != required ||
      image->Image() != target->view.image || image->View() != target->view.imageView ||
      image->Generation() != target->handle.imageGeneration ||
      image->ExecutionContext() != m_executionContext ||
      image->Layout() != target->view.layout)
    return std::nullopt;
  return VulkanOutputExternalWriteView{target->view, image->Usage()};
}

bool VulkanOutputTargetPool::BeginExternalWrite(const VulkanOutputTargetLease& lease) noexcept
{
  if (!ObserveExternalWriteTarget(lease))
    return false;
  auto* target = Find(lease.m_handle);
  // Owner-serialized allocation watermark is only a rejection bound, not a
  // causal proof of GPU issue. The render adapter must supply its exact receipt.
  target->externalWriteMarkerFloor = m_completion->LastAllocatedValue();
  const auto before = target->state;
  target->state = VulkanOutputTargetState::EXTERNAL_WRITE;
  RecordSlotTransition(*target, before, target->state,
                       VulkanOutputTargetPoolStatus::ACQUIRED, 10);
  return true;
}

const pl_tex_t* VulkanOutputTargetPool::BeginLibplaceboWrite(
    const VulkanOutputTargetLease& lease, VulkanLibplaceboBackend& backend) noexcept
{
  if (!ObserveExternalWriteTarget(lease) || !m_completion)
    return nullptr;
  auto* target = Find(lease.m_handle);
  auto* resource = target->target->Resource();
  if (!resource->RegisterLibplaceboOutputImage(backend) ||
      !backend.CanReleaseOutputImage(resource->m_guiImage, *m_completion))
    return nullptr;
  if (!BeginExternalWrite(lease))
    return nullptr;
  target->libplaceboWrite = true;
  if (!backend.ReleaseOutputImage(resource->m_guiImage, *m_completion))
  {
    Contain(*target);
    return nullptr;
  }
  return resource->m_guiImage->m_texture;
}

bool VulkanOutputTargetPool::MatchesLibplaceboWrite(
    const VulkanOutputTargetLease& lease, const VulkanLibplaceboBackend& backend,
    const VulkanCompletionAuthority& completion, const pl_tex_t* texture) const noexcept
{
  const auto* target = Find(lease.m_handle);
  if (!lease.IsValid() || lease.m_pool != this || !target || !target->libplaceboWrite ||
      target->state != VulkanOutputTargetState::EXTERNAL_WRITE || !target->target ||
      m_completion != &completion || !texture)
    return false;
  const auto& image = target->target->Resource()->m_guiImage;
  return image && image->m_backend == &backend && image->m_texture == texture &&
         image->m_accessActive && image->m_libplaceboOwned && !image->m_contained;
}

bool VulkanOutputTargetPool::ReturnLibplaceboWrite(const VulkanOutputTargetLease& lease) noexcept
{
  auto* target = Find(lease.m_handle);
  if (!lease.IsValid() || lease.m_pool != this || !target || !target->libplaceboWrite ||
      target->state != VulkanOutputTargetState::EXTERNAL_WRITE || !target->target || !m_completion)
    return false;
  auto& image = target->target->Resource()->m_guiImage;
  return image && image->m_backend && image->m_backend->HoldOutputImage(image);
}

std::optional<VulkanCompletionWait> VulkanOutputTargetPool::ReturnedLibplaceboWriteWait(
    const VulkanOutputTargetLease& lease, const VulkanCompletionAuthority& completion) const noexcept
{
  const auto* target = Find(lease.m_handle);
  if (!lease.IsValid() || lease.m_pool != this || !target || !target->libplaceboWrite ||
      target->state != VulkanOutputTargetState::EXTERNAL_WRITE || !target->target ||
      m_completion != &completion)
    return std::nullopt;
  const auto& image = target->target->Resource()->m_guiImage;
  if (!image || !image->m_backend || !image->m_accessActive || image->m_libplaceboOwned ||
      image->m_contained || image->m_outputCompletion.IsValid() ||
      image->m_ownershipSemaphore == VK_NULL_HANDLE || image->m_ownershipSignalValue == 0)
    return std::nullopt;
  return VulkanCompletionWait{image->m_ownershipSemaphore, image->m_ownershipSignalValue};
}

VulkanOutputTargetPoolStatus VulkanOutputTargetPool::BindLibplaceboWriteCompletion(
    VulkanOutputTargetLease& lease, const VulkanGpuCompletionDependency& dependency) noexcept
{
  const auto wait = m_completion ? ReturnedLibplaceboWriteWait(lease, *m_completion)
                                 : std::nullopt;
  if (!wait || !dependency.WaitsFor(*wait) ||
      !ValidToken(dependency.Token(), *m_completion, m_executionContext))
    return ContainAfterIssue(lease);
  auto* target = Find(lease.m_handle);
  target->target->Resource()->m_guiImage->m_outputCompletion = dependency.Token();
  return MarkExternalWriteSubmitted(lease, dependency);
}

VulkanOutputTargetPoolStatus VulkanOutputTargetPool::FinishLibplaceboWrite(
    VulkanOutputTargetLease& lease) noexcept
{
  const auto* target = Find(lease.m_handle);
  if (!lease.IsValid() || lease.m_pool != this || !target || !target->libplaceboWrite ||
      target->state != VulkanOutputTargetState::EXTERNAL_WRITE || !target->target || !m_completion)
    return VulkanOutputTargetPoolStatus::INVALID_HANDLE;
  if (!ReturnLibplaceboWrite(lease))
    return ContainAfterIssue(lease);
  const auto wait = ReturnedLibplaceboWriteWait(lease, *m_completion);
  VulkanGpuCompletionDependency dependency;
  if (!wait || m_completion->IssueMarkerAfterWait(dependency, wait->semaphore, wait->value) !=
                   VulkanCompletionIssueStatus::SUCCESS)
    return ContainAfterIssue(lease);
  return BindLibplaceboWriteCompletion(lease, dependency);
}

VulkanOutputTargetPoolStatus VulkanOutputTargetPool::MarkExternalWriteSubmitted(
    VulkanOutputTargetLease& lease, const VulkanGpuCompletionDependency& dependency) noexcept
{
  auto* target = Find(lease.m_handle);
  if (lease.m_pool != this || !lease.m_active || !target ||
      target->state != VulkanOutputTargetState::EXTERNAL_WRITE)
    return VulkanOutputTargetPoolStatus::INVALID_HANDLE;
  const auto& token = dependency.Token();
  const auto* resource = target->target ? target->target->Resource() : nullptr;
  if ((target->libplaceboWrite &&
       (!resource || !resource->m_guiImage || resource->m_guiImage->m_libplaceboOwned ||
        resource->m_guiImage->m_outputCompletion != token)) ||
      !dependency.IsValid() || !ValidToken(token, *m_completion, m_executionContext) ||
      token.timelineValue <= target->externalWriteMarkerFloor ||
      token.timelineValue > m_completion->LastAllocatedValue())
  {
    // Release or rendering may already have happened. An invalid or old marker
    // must not turn this image into an ordinary free output reservation.
    Contain(*target);
    InvalidateLease(lease);
    return VulkanOutputTargetPoolStatus::CONTAINED;
  }
  target->token = token;
  target->externalWriteLayoutPending = true;
  const auto before = target->state;
  target->state = VulkanOutputTargetState::PENDING;
  RecordSlotTransition(*target, before, target->state,
                       VulkanOutputTargetPoolStatus::PENDING, 11);
  return VulkanOutputTargetPoolStatus::PENDING;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetPool::MarkSubmitted(
    VulkanOutputTargetLease& lease,
    const VulkanGpuCompletionDependency& acceptedProducer,
    VkImageLayout finalLayout) noexcept
{
  auto* target = Find(lease.m_handle);
  if (!target || lease.m_pool != this || !lease.m_active ||
      target->state != VulkanOutputTargetState::ACQUIRED)
    return VulkanOutputTargetPoolStatus::INVALID_HANDLE;
  if (!acceptedProducer.IsValid() || finalLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
      target->queuedProducerLayout != finalLayout)
    return VulkanOutputTargetPoolStatus::INVALID_MARKER;
  const auto result = MarkSubmitted(lease, acceptedProducer.Token());
  if (result == VulkanOutputTargetPoolStatus::PENDING)
    target->acceptedProducer = acceptedProducer;
  return result;
}

bool VulkanOutputTargetPool::ReserveDependentRead(
    VulkanOutputTargetLease& lease, const VulkanGpuCompletionDependency& producer) noexcept
{
  auto* target = Find(lease.m_handle);
  if (!target || lease.m_pool != this || !lease.m_active ||
      target->state != VulkanOutputTargetState::PENDING || !producer.IsValid() ||
      target->acceptedProducer != producer || target->token != producer.Token() ||
      target->queuedProducerLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
      target->externalWriteLayoutPending || target->libplaceboWrite ||
      target->dependentReadReserved || target->dependentReadSubmitted)
    return false;
  target->dependentReadReserved = true;
  target->dependentReadEntered = false;
  target->dependentReadRecording = {};
  target->dependentReadLayout = *target->queuedProducerLayout;
  return true;
}

bool VulkanOutputTargetPool::RecordDependentReadLayoutBarrier(
    VulkanOutputTargetLease& lease, const VulkanCommandRecording& recording,
    VkImageLayout oldLayout, VkImageLayout newLayout) noexcept
{
  auto* target = Find(lease.m_handle);
  if (!target || lease.m_pool != this || !lease.m_active ||
      target->state != VulkanOutputTargetState::PENDING || !target->dependentReadReserved ||
      target->dependentReadSubmitted || oldLayout != target->dependentReadLayout ||
      !recording.IsValid() || recording.executionContext != m_executionContext ||
      (target->dependentReadEntered &&
       (recording.instance != target->dependentReadRecording.instance ||
        recording.commandBuffer != target->dependentReadRecording.commandBuffer ||
        recording.slot != target->dependentReadRecording.slot)) ||
      !target->target || !target->target->Resource())
    return false;
  // This initial continuation contract is a transfer read restoring the producer's
  // final layout. Keep that planned state distinct from the CPU-completed layout.
  if ((!target->dependentReadEntered &&
       (oldLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
        newLayout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)) ||
      (target->dependentReadEntered &&
       (oldLayout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL ||
        newLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)))
    return false;
  if (!target->target->Resource()->RecordQueuedLayoutBarrier(recording.commandBuffer,
                                                              oldLayout, newLayout))
    return false;
  target->dependentReadRecording = recording;
  target->dependentReadEntered = true;
  target->dependentReadLayout = newLayout;
  return true;
}

bool VulkanOutputTargetPool::CancelUnsubmittedDependentRead(VulkanOutputTargetLease& lease) noexcept
{
  auto* target = Find(lease.m_handle);
  if (!target || lease.m_pool != this || !lease.m_active ||
      target->state != VulkanOutputTargetState::PENDING || !target->dependentReadReserved ||
      target->dependentReadSubmitted)
    return false;
  target->dependentReadReserved = false;
  target->dependentReadEntered = false;
  target->dependentReadRecording = {};
  target->dependentReadLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  return true;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetPool::MarkDependentReadSubmitted(
    VulkanOutputTargetLease& lease, const VulkanAcceptedTransferContinuation& accepted) noexcept
{
  auto* target = Find(lease.m_handle);
  if (!target || lease.m_pool != this || !lease.m_active ||
      target->state != VulkanOutputTargetState::PENDING || !target->dependentReadReserved ||
      target->dependentReadSubmitted)
    return VulkanOutputTargetPoolStatus::INVALID_HANDLE;
  const auto& consumer = accepted.Consumer();
  const auto& recording = accepted.Recording();
  if (!accepted.IsValid() || accepted.Producer() != target->acceptedProducer ||
      !ValidToken(consumer.Token(), *m_completion, m_executionContext) ||
      consumer.Token().timelineValue <= target->token.timelineValue ||
      !target->dependentReadEntered || target->dependentReadLayout != target->queuedProducerLayout ||
      recording.instance != target->dependentReadRecording.instance ||
      recording.commandBuffer != target->dependentReadRecording.commandBuffer ||
      recording.slot != target->dependentReadRecording.slot ||
      recording.executionContext != m_executionContext)
  {
    Contain(*target);
    InvalidateLease(lease);
    return VulkanOutputTargetPoolStatus::CONTAINED;
  }
  // The single lease now owns the later accepted read. Producer completion alone
  // cannot recycle the image. The producer command/input owners settle independently.
  target->token = consumer.Token();
  target->dependentReadReserved = false;
  target->dependentReadSubmitted = true;
  RecordSlotTransition(*target, target->state, target->state,
                       VulkanOutputTargetPoolStatus::PENDING, 10);
  return VulkanOutputTargetPoolStatus::PENDING;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetPool::ContainAfterIssue(
    VulkanOutputTargetLease& lease) noexcept
{
  auto* target = Find(lease.m_handle);
  if (!target || !lease.m_active ||
      (target->state != VulkanOutputTargetState::ACQUIRED &&
       target->state != VulkanOutputTargetState::PENDING &&
       target->state != VulkanOutputTargetState::EXTERNAL_WRITE))
    return VulkanOutputTargetPoolStatus::INVALID_HANDLE;
  Contain(*target);
  InvalidateLease(lease);
  return VulkanOutputTargetPoolStatus::CONTAINED;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetPool::ReleaseAcquired(
    VulkanOutputTargetLease& lease) noexcept
{
  auto* target = Find(lease.m_handle);
  if (!target || !lease.m_active || target->state != VulkanOutputTargetState::ACQUIRED)
    return VulkanOutputTargetPoolStatus::INVALID_HANDLE;
  const auto before = target->state;
  target->state = VulkanOutputTargetState::FREE;
  target->token = {};
  RecordSlotTransition(*target, before, target->state,
                       VulkanOutputTargetPoolStatus::RETIRED, 4);
  AdvanceGeneration(*target);
  InvalidateLease(lease);
  return VulkanOutputTargetPoolStatus::RETIRED;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetPool::Poll() noexcept
{
  bool pending = false;
  bool contained = false;
  bool complete = false;
  for (auto& target : m_targets)
  {
    if (target.state != VulkanOutputTargetState::PENDING)
      continue;
    const auto status = PollTarget(target);
    pending |= status == VulkanOutputTargetPoolStatus::PENDING;
    contained |= status == VulkanOutputTargetPoolStatus::CONTAINED;
    complete |= status == VulkanOutputTargetPoolStatus::COMPLETE;
  }
  if (contained)
    return VulkanOutputTargetPoolStatus::CONTAINED;
  if (pending)
    return VulkanOutputTargetPoolStatus::PENDING;
  return complete ? VulkanOutputTargetPoolStatus::COMPLETE
                  : VulkanOutputTargetPoolStatus::RETIRED;
}

bool VulkanOutputTargetPool::HasOutstandingOwnership() const noexcept
{
  for (const auto& target : m_targets)
  {
    if (target.state != VulkanOutputTargetState::FREE)
      return true;
  }
  return false;
}

bool VulkanOutputTargetPool::PrepareForLibplaceboRetirement(bool waitForFinalShutdown) noexcept
{
  if (HasOutstandingOwnership())
    return false;
  if (!m_libplaceboRetiring && std::none_of(m_targets.begin(), m_targets.end(), [](const auto& t) {
        return t.target && t.target->Resource() && t.target->Resource()->m_guiImage;
      }))
    return true;
  m_libplaceboRetiring = true;
  bool ready = true;
  for (auto& target : m_targets)
  {
    if (target.target && target.target->Resource() &&
        !target.target->Resource()->PrepareForPermanentRetirement(nullptr, waitForFinalShutdown))
      ready = false;
  }
  return ready;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetPool::Poll(
    const VulkanOutputTargetHandle& handle) noexcept
{
  auto* target = Find(handle);
  if (!target || target->state != VulkanOutputTargetState::PENDING)
    return VulkanOutputTargetPoolStatus::INVALID_HANDLE;
  return PollTarget(*target);
}

VulkanOutputTargetPoolStatus VulkanOutputTargetPool::PollTarget(Target& target) noexcept
{
  const auto status = m_completion->Poll(target.token);
  if (status == VulkanCompletionPollStatus::PENDING)
    return VulkanOutputTargetPoolStatus::PENDING;
  if (status == VulkanCompletionPollStatus::COMPLETE)
  {
    // A reserved read may still be recorded/submitted. Do not expose COMPLETE or
    // permit retirement until that reservation is cancelled or the consumer settles.
    if (target.dependentReadReserved)
      return VulkanOutputTargetPoolStatus::PENDING;
    if (target.externalWriteLayoutPending)
    {
      auto* resource = target.target ? target.target->Resource() : nullptr;
      if (target.libplaceboWrite)
      {
        const auto image = resource ? resource->m_guiImage : nullptr;
        if (!image || !image->m_outputImage || !image->m_accessActive || image->m_libplaceboOwned ||
            image->m_contained || image->m_outputCompletion != target.token)
        {
          Contain(target);
          return VulkanOutputTargetPoolStatus::CONTAINED;
        }
      }
      // Commit the native layout only after exact ownership and completion validation.
      if (!resource || !resource->CommitRecordedLayout(
                           target.view.layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL))
      {
        Contain(target);
        return VulkanOutputTargetPoolStatus::CONTAINED;
      }
      if (target.libplaceboWrite)
      {
        auto& image = resource->m_guiImage;
        target.completedLibplaceboWrite = target.token;
        image->m_outputCompletion = {};
        image->m_accessActive = false;
        target.libplaceboWrite = false;
      }
      target.view.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      target.externalWriteLayoutPending = false;
      target.externalWriteCompleted = true;
      target.externalWriteMarkerFloor = 0;
    }
    if (target.dependentReadSubmitted)
    {
      if (!target.queuedProducerLayout || !target.target || !target.target->Resource() ||
          !target.target->Resource()->CommitRecordedLayout(target.view.layout,
                                                            *target.queuedProducerLayout))
      {
        Contain(target);
        return VulkanOutputTargetPoolStatus::CONTAINED;
      }
      target.view.layout = *target.queuedProducerLayout;
      target.dependentReadSubmitted = false;
      target.dependentReadEntered = false;
      target.dependentReadRecording = {};
      target.dependentReadLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    }
    target.acceptedProducer = {};
    const auto before = target.state;
    const auto completion = target.token;
    target.token = {};
    target.state = VulkanOutputTargetState::COMPLETE;
    RecordSlotTransition(target, before, target.state,
                         VulkanOutputTargetPoolStatus::COMPLETE, 5, &completion);
    return VulkanOutputTargetPoolStatus::COMPLETE;
  }
  if (status != VulkanCompletionPollStatus::PENDING)
    RecordSlotTransition(target, target.state, VulkanOutputTargetState::RETIRING,
                         VulkanOutputTargetPoolStatus::CONTAINED,
                         static_cast<uint16_t>(status), &target.token);
  Contain(target);
  return VulkanOutputTargetPoolStatus::CONTAINED;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetPool::RetireComplete(
    VulkanOutputTargetLease& lease) noexcept
{
  auto* target = Find(lease.m_handle);
  if (!target || !lease.m_active || target->state != VulkanOutputTargetState::COMPLETE)
    return VulkanOutputTargetPoolStatus::INVALID_HANDLE;
  const auto before = target->state;
  target->state = VulkanOutputTargetState::FREE;
  target->token = {};
  RecordSlotTransition(*target, before, target->state,
                       VulkanOutputTargetPoolStatus::RETIRED, 6);
  AdvanceGeneration(*target);
  InvalidateLease(lease);
  return VulkanOutputTargetPoolStatus::RETIRED;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetPool::MarkCompletedReadSubmitted(
    VulkanOutputTargetLease& lease, const VulkanCompletionToken& token) noexcept
{
  auto* target = Find(lease.m_handle);
  if (!target || !lease.m_active || target->state != VulkanOutputTargetState::COMPLETE ||
      target->token.semaphore != VK_NULL_HANDLE)
    return VulkanOutputTargetPoolStatus::INVALID_HANDLE;
  if (!ValidToken(token, *m_completion, m_executionContext))
  {
    // Work may already have been submitted by the caller. Without its exact
    // completion identity this live-device resource cannot safely be reused.
    Contain(*target);
    InvalidateLease(lease);
    return VulkanOutputTargetPoolStatus::CONTAINED;
  }
  target->token = token;
  const auto before = target->state;
  target->state = VulkanOutputTargetState::PENDING;
  RecordSlotTransition(*target, before, target->state,
                       VulkanOutputTargetPoolStatus::PENDING, 7);
  return VulkanOutputTargetPoolStatus::PENDING;
}

bool VulkanOutputTargetPool::RecordLayoutBarrier(const VulkanOutputTargetLease& lease,
                                                VkCommandBuffer commandBuffer,
                                                VkImageLayout oldLayout,
                                                VkImageLayout newLayout) noexcept
{
  auto* target = Find(lease.m_handle);
  if (!target || !lease.m_active || target->state != VulkanOutputTargetState::ACQUIRED ||
      !target->target || !target->target->Resource() ||
      !target->target->Resource()->RecordLayoutBarrier(commandBuffer, oldLayout, newLayout))
    return false;
  // Track only a continuous sequence. Legacy callers retain their existing recording
  // behaviour, but an unqualified chain cannot authorize a pending dependent read.
  if (target->queuedProducerLayout == oldLayout)
    target->queuedProducerLayout = newLayout;
  else
    target->queuedProducerLayout.reset();
  return true;
}

bool VulkanOutputTargetPool::CommitLayout(const VulkanOutputTargetLease& lease,
                                          VkImageLayout expectedOld,
                                          VkImageLayout newLayout) noexcept
{
  auto* target = Find(lease.m_handle);
  if (!target || !lease.m_active || target->state == VulkanOutputTargetState::EXTERNAL_WRITE ||
      target->externalWriteLayoutPending || target->dependentReadReserved ||
      target->dependentReadSubmitted || !target->target || !target->target->Resource() ||
      !target->target->Resource()->CommitRecordedLayout(expectedOld, newLayout))
    return false;
  target->view.layout = newLayout;
  return true;
}

bool VulkanOutputTargetPool::RecordCompletedReadLayoutBarrier(
    const VulkanOutputTargetLease& lease,
    VkCommandBuffer commandBuffer,
    VkImageLayout oldLayout,
    VkImageLayout newLayout) noexcept
{
  auto* target = Find(lease.m_handle);
  return target != nullptr && lease.m_active && target->state == VulkanOutputTargetState::COMPLETE &&
         target->token.semaphore == VK_NULL_HANDLE && target->target && target->target->Resource() &&
         target->view.layout == oldLayout && commandBuffer != VK_NULL_HANDLE &&
         target->target->Resource()->RecordLayoutBarrier(commandBuffer, oldLayout, newLayout);
}

bool VulkanOutputTargetPool::CommitCompletedReadLayout(VulkanOutputTargetLease& lease,
                                                       VkImageLayout expectedOld,
                                                       VkImageLayout newLayout) noexcept
{
  auto* target = Find(lease.m_handle);
  if (!target || !lease.m_active || target->state != VulkanOutputTargetState::COMPLETE ||
      target->token.semaphore != VK_NULL_HANDLE || !target->target ||
      !target->target->Resource() || target->view.layout != expectedOld ||
      !target->target->Resource()->CommitRecordedLayout(expectedOld, newLayout))
    return false;
  target->view.layout = newLayout;
  lease.m_view.layout = newLayout;
  return true;
}

VulkanOutputTargetState VulkanOutputTargetPool::State(std::size_t slot) const noexcept
{
  return slot < m_targets.size() ? m_targets[slot].state : VulkanOutputTargetState::RETIRING;
}

std::optional<VulkanOutputTargetSlotObservation> VulkanOutputTargetPool::ObserveSlot(
    std::size_t slotIndex) const noexcept
{
  if (slotIndex >= m_targets.size())
    return std::nullopt;
  const auto& target = m_targets[slotIndex];
  const bool targetPresent = target.target != nullptr;
  const auto* resource = targetPresent ? target.target->Resource() : nullptr;
  const auto* image = resource ? resource->Image() : nullptr;
  return VulkanOutputTargetSlotObservation{
      target.handle, target.state, target.token, targetPresent,
      target.target && target.target->IsValid() && image && image->IsValid() &&
          target.handle.poolGeneration == m_poolGeneration &&
          target.handle.executionContext == m_executionContext &&
          target.view.handle == target.handle, target.view.layout};
}

bool VulkanOutputTargetPool::IsExactHandleCurrent(
    const VulkanOutputTargetHandle& handle) const noexcept
{
  return handle.IsValid() && handle.slot < m_targets.size() &&
         m_targets[handle.slot].handle == handle;
}

VulkanOutputTargetPool::Target* VulkanOutputTargetPool::Find(
    const VulkanOutputTargetHandle& handle) noexcept
{
  if (handle.slot >= m_targets.size())
    return nullptr;
  auto& target = m_targets[handle.slot];
  return target.handle == handle ? &target : nullptr;
}

const VulkanOutputTargetPool::Target* VulkanOutputTargetPool::Find(
    const VulkanOutputTargetHandle& handle) const noexcept
{
  if (handle.slot >= m_targets.size())
    return nullptr;
  const auto& target = m_targets[handle.slot];
  return target.handle == handle ? &target : nullptr;
}

void VulkanOutputTargetPool::InvalidateLease(VulkanOutputTargetLease& lease) noexcept
{
  lease.m_active = false;
  lease.m_pool = nullptr;
}

void VulkanOutputTargetPool::Contain(Target& target) noexcept
{
  const auto before = target.state;
  const auto completion = target.token;
  if (target.target)
  {
    auto* resource = target.target->Resource();
    if (resource && resource->m_guiImage && resource->m_guiImage->m_backend)
    {
      // A wrapped native allocation must remain pinned while the backend may still
      // reference it. Device-loss abandonment has its own exact terminal authority.
      auto& image = resource->m_guiImage;
      if (image->m_image && image->m_image->IsValid())
        image->m_backend->ContainGuiImage(image);
    }
    else
      target.target->Contain();
  }
  target.libplaceboWrite = false;
  target.state = VulkanOutputTargetState::RETIRING;
  target.token = {};
  target.externalWriteLayoutPending = false;
  target.externalWriteCompleted = false;
  target.completedLibplaceboWrite = {};
  target.externalWriteMarkerFloor = 0;
  RecordSlotTransition(target, before, target.state,
                       VulkanOutputTargetPoolStatus::CONTAINED, 8, &completion);
}

void VulkanOutputTargetPool::RecordSlotTransition(
    const Target& target,
    VulkanOutputTargetState before,
    VulkanOutputTargetState after,
    VulkanOutputTargetPoolStatus status,
    uint16_t reason,
    const VulkanCompletionToken* completion) const noexcept
{
  const auto& token = completion ? *completion : target.token;
  const auto event = after == VulkanOutputTargetState::FREE
                         ? KODI::UTILS::FlightEvent::FREE
                     : after == VulkanOutputTargetState::RETIRING
                         ? KODI::UTILS::FlightEvent::RETIRE
                     : reason == 1 ? KODI::UTILS::FlightEvent::ADMIT
                     : reason == 5 ? KODI::UTILS::FlightEvent::COMPLETE
                                   : KODI::UTILS::FlightEvent::STATE;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::OUTPUT_SLOT,
      event,
      static_cast<uint16_t>(status), reason,
      {target.handle.poolGeneration, target.handle.slot, target.handle.slotGeneration,
       target.handle.targetGeneration, m_commandOrigin.ownerIdentity,
       m_commandOrigin.runtimeGeneration, m_executionContext.contextGeneration,
       static_cast<uint64_t>(before), static_cast<uint64_t>(after),
       token.timelineValue, token.presentationGeneration,
       (static_cast<uint64_t>(token.queue.family) << 32) | token.queue.index});
  if (KODI::UTILS::FlightRecorderProfileIsEnabled(
          KODI::UTILS::FlightRecorderProfile::FULL))
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VULKAN_RESOURCE, event,
        static_cast<uint16_t>(status),
        static_cast<uint16_t>(KODI::UTILS::FlightVulkanResourceReason::OUTPUT_TARGET),
        {target.handle.poolGeneration, target.handle.slot, target.handle.slotGeneration,
         target.handle.targetGeneration, target.handle.imageGeneration,
         m_commandOrigin.ownerIdentity, m_commandOrigin.runtimeGeneration,
         m_executionContext.contextGeneration, static_cast<uint64_t>(before),
         static_cast<uint64_t>(after), token.timelineValue,
         (static_cast<uint64_t>(token.queue.family) << 32) | token.queue.index});
  }
}

void VulkanOutputTargetPool::AdvanceGeneration(Target& target) noexcept
{
  target.externalWriteCompleted = false;
  target.completedLibplaceboWrite = {};
  target.handle.slotGeneration = NextGeneration();
  target.handle.targetGeneration = NextGeneration();
  target.view.handle = target.handle;
  target.view.layout = VK_IMAGE_LAYOUT_UNDEFINED;
  target.queuedProducerLayout.reset();
  target.acceptedProducer = {};
  target.dependentReadLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  target.dependentReadRecording = {};
  target.dependentReadReserved = false;
  target.dependentReadEntered = false;
  target.dependentReadSubmitted = false;
}

void VulkanOutputTargetPool::AbandonLease(VulkanOutputTargetLease& lease) noexcept
{
  if (auto* target = Find(lease.m_handle))
  {
    if (target->state == VulkanOutputTargetState::ACQUIRED)
    {
      const auto before = target->state;
      target->state = VulkanOutputTargetState::FREE;
      RecordSlotTransition(*target, before, target->state,
                           VulkanOutputTargetPoolStatus::RETIRED, 9);
      AdvanceGeneration(*target);
    }
    else if (target->state == VulkanOutputTargetState::PENDING ||
             target->state == VulkanOutputTargetState::EXTERNAL_WRITE)
      Contain(*target);
  }
  InvalidateLease(lease);
}
} // namespace KODI::RENDERING::VULKAN

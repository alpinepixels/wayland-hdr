#include "VulkanGuiTargetPool.h"

#include "VulkanLibplaceboBackend.h"
#include "VulkanGuiNavigationTrace.h"
#include "VulkanGuiWorkingTargetContract.h"
#include "utils/FlightRecorder.h"
#include "utils/FlightOwnerCausality.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"

#include <algorithm>
#include <limits>
#include <new>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
VulkanGuiLibplaceboReadAccess::VulkanGuiLibplaceboReadAccess(
    VulkanGuiTargetPool& pool,
    VulkanGuiCompletedTargetLease lease,
    VulkanLibplaceboBackend& backend,
    std::shared_ptr<VulkanLibplaceboGuiImage> image) noexcept
  : m_pool(&pool),
    m_lease(std::move(lease)),
    m_backend(&backend),
    m_image(std::move(image)),
    m_state(State::RELEASED)
{
}

VulkanGuiLibplaceboReadAccess::~VulkanGuiLibplaceboReadAccess()
{
  if (m_state == State::RELEASED || m_state == State::RETURNED)
    Contain(nullptr);
}

VulkanGuiLibplaceboReadAccess::VulkanGuiLibplaceboReadAccess(
    VulkanGuiLibplaceboReadAccess&& other) noexcept
  : m_pool(std::exchange(other.m_pool, nullptr)),
    m_lease(std::move(other.m_lease)),
    m_backend(std::exchange(other.m_backend, nullptr)),
    m_image(std::move(other.m_image)),
    m_state(std::exchange(other.m_state, State::INVALID))
{
}

VulkanGuiLibplaceboReadAccess& VulkanGuiLibplaceboReadAccess::operator=(
    VulkanGuiLibplaceboReadAccess&& other) noexcept
{
  if (this != &other)
  {
    if (m_state == State::RELEASED || m_state == State::RETURNED)
      Contain(nullptr);
    m_pool = std::exchange(other.m_pool, nullptr);
    m_lease = std::move(other.m_lease);
    m_backend = std::exchange(other.m_backend, nullptr);
    m_image = std::move(other.m_image);
    m_state = std::exchange(other.m_state, State::INVALID);
  }
  return *this;
}

bool VulkanGuiLibplaceboReadAccess::IsValid() const noexcept
{
  return m_pool && m_lease.IsValid() && m_backend && m_image &&
         (m_state == State::RELEASED || m_state == State::RETURNED);
}

const ::pl_tex_t* VulkanGuiLibplaceboReadAccess::Texture() const noexcept
{
  return m_state == State::RELEASED && IsValid() && m_image->m_accessActive &&
                 m_image->m_libplaceboOwned && !m_image->m_contained
             ? m_image->m_texture
             : nullptr;
}

bool VulkanGuiLibplaceboReadAccess::MatchesExecution(
    const ::pl_gpu_t* gpu, const VulkanCompletionAuthority& completion) const noexcept
{
  return Texture() && gpu && m_backend->Gpu() == gpu && m_pool->m_completion == &completion &&
         m_backend->ExecutionContext() == completion.ExecutionContext();
}

bool VulkanGuiLibplaceboReadAccess::ReturnToNative() noexcept
{
  if (m_state != State::RELEASED || !IsValid() || !m_backend->HoldGuiImage(m_image))
  {
    Contain(nullptr);
    return false;
  }
  m_state = State::RETURNED;
  return true;
}

std::optional<VulkanCompletionWait> VulkanGuiLibplaceboReadAccess::ReturnedOwnershipWait(
    const VulkanCompletionAuthority& completion) const noexcept
{
  if (m_state != State::RETURNED || !IsValid() || m_pool->m_completion != &completion ||
      m_image->m_libplaceboOwned || m_image->m_openReadAccesses != 0 || m_image->m_contained ||
      m_image->m_ownershipSemaphore == VK_NULL_HANDLE || m_image->m_ownershipSignalValue == 0)
    return std::nullopt;
  return VulkanCompletionWait{m_image->m_ownershipSemaphore, m_image->m_ownershipSignalValue};
}

VulkanGuiTargetPoolStatus VulkanGuiLibplaceboReadAccess::BindAcceptedCompletion(
    const VulkanCompletionToken& token,
    const VulkanGpuCompletionDependency& dependency) noexcept
{
  if (m_state != State::RETURNED || !IsValid() || !dependency.IsValid() ||
      dependency.Token() != token || !m_pool->m_completion || !token.IsValid() ||
      token.executionContext != m_pool->m_executionContext ||
      token.executionContext != m_pool->m_completion->ExecutionContext() ||
      token.queue != m_pool->m_completion->QueueCoordinate() ||
      token.semaphore != m_pool->m_completion->Semaphore())
  {
    const bool exactDependency =
        dependency.IsValid() && dependency.Token() == token && m_pool && m_pool->m_completion &&
        token.executionContext == m_pool->m_executionContext &&
        token.executionContext == m_pool->m_completion->ExecutionContext() &&
        token.queue == m_pool->m_completion->QueueCoordinate() &&
        token.semaphore == m_pool->m_completion->Semaphore();
    Contain(exactDependency ? &dependency : nullptr);
    return VulkanGuiTargetPoolStatus::INVALID_LEASE;
  }

  if (!m_backend->RecordGuiImageCompletion(m_image, dependency, *m_pool->m_completion))
  {
    Contain(&dependency);
    return VulkanGuiTargetPoolStatus::CONTAINED;
  }

  const auto status = m_pool->MarkConsumerPending(m_lease, token);
  if (status != VulkanGuiTargetPoolStatus::ACQUIRED)
  {
    Contain(&dependency);
    return status;
  }

  m_state = State::COMPLETE;
  m_pool = nullptr;
  m_backend = nullptr;
  m_image.reset();
  return status;
}

void VulkanGuiLibplaceboReadAccess::ContainWithoutCompletion() noexcept
{
  if (m_state == State::RELEASED || m_state == State::RETURNED)
    Contain(nullptr);
}

void VulkanGuiLibplaceboReadAccess::ContainWithCompletion(
    const VulkanGpuCompletionDependency& dependency) noexcept
{
  if ((m_state == State::RELEASED || m_state == State::RETURNED) && dependency.IsValid())
    Contain(&dependency);
}

void VulkanGuiLibplaceboReadAccess::Contain(
    const VulkanGpuCompletionDependency* dependency) noexcept
{
  if (m_backend)
    m_backend->ContainGuiImage(m_image);
  if (m_pool && m_lease.IsValid())
  {
    if (dependency && dependency->IsValid())
      static_cast<void>(m_pool->ContainConsumerAfterIssue(m_lease, *dependency));
    else
      static_cast<void>(m_pool->ContainConsumerAfterIssue(m_lease));
  }
  m_state = State::CONTAINED;
  m_pool = nullptr;
  m_backend = nullptr;
}

namespace
{
void RecordGuiPoolReturn(uint64_t site, VulkanGuiTargetPoolStatus status,
                         const VulkanGuiTargetSlotIdentity* identity,
                         uint64_t stateBefore, uint64_t stateAfter,
                         uint64_t contentGeneration, uint64_t readers,
                         uint64_t completionToken, uint64_t predicate,
                         uint64_t expected, uint64_t observed, uint64_t nextEdge,
                         uint16_t availability, bool asynchronous) noexcept
{
  if (!KODI::UTILS::FlightRecorderIsEnabled())
    return;
  static_cast<void>(readers);
  if (availability == 0 && !asynchronous && status != VulkanGuiTargetPoolStatus::ACQUIRED)
    availability = 1; // Pool refusal is not self-progressing; caller or owner must act.
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::GUI_OUTPUT_LIFECYCLE,
      KODI::UTILS::FlightEvent::STATE,
      static_cast<uint16_t>(availability | (asynchronous ? 4 : 0) |
                            (asynchronous && (site == 202 || site == 203 || site == 207 ||
                                              site == 208 || site == 400) ? 8 : 0)), 347,
      {KODI::UTILS::CurrentFlightDiagnosticOpportunityIdentity(), site,
       static_cast<uint64_t>(status), stateBefore, stateAfter,
       identity ? identity->poolGeneration : 0, identity ? identity->slot : UINT64_MAX,
       identity ? identity->slotGeneration : 0, identity ? identity->targetGeneration : 0,
       completionToken, identity ? contentGeneration : readers,
       ((predicate & 0xffff) << 48) | ((expected & 0xffff) << 32) |
           ((observed & 0xffff) << 16) | (nextEdge & 0xffff)});
}

void LogPixelProbeResult(const VulkanGuiTargetSlotIdentity& id,
                         const VulkanOffscreenTarget& target,
                         VkExtent2D targetExtent,
                         const VulkanGuiPixelProbeSelection& selection,
                         const VulkanGuiPixelProbeResult& result)
{
  CLog::Log(LOGINFO,
            "VULKAN-GUI-PIXEL-PROBE phase=RESULT poolGeneration={} slot={} "
            "slotGeneration={} targetGeneration={} imageGeneration={} frameSequence={} "
            "targetFrameGeneration={} itemOrdinal={} windowId={} controlId={} "
            "sourceInstance={} sourceGeneration={} snapshotIdentity={} x={} y={} "
            "raw=({}, {}, {}, {}) rgba=({}, {}, {}, {}) sourceRGBA=({}, {}, {}, {}) "
            "sourceRGBA01=({}, {}, {}, {}) sourceUV=({}, {}) sourceTexel=({}, {}) "
            "sourceTexelKind=nearest_snapshot_reference sourcePitch={} "
            "sourceRegion3x3Nonzero={} sampling={} sourceExtent={}x{} targetExtent={}x{} "
            "expectedPredicate=nonzero_source_region_no_other_item_overlap "
            "targetAlphaNonzero={} status=SUCCESS",
            id.poolGeneration, id.slot, id.slotGeneration, id.targetGeneration,
            target.ImageGeneration(), selection.frameSequence, selection.targetFrameGeneration,
            selection.itemOrdinal, selection.windowId, selection.controlId,
            selection.source.instance.value, selection.source.generation.value,
            selection.snapshotIdentity, selection.x, selection.y, result.raw[0], result.raw[1],
            result.raw[2], result.raw[3], result.rgba[0], result.rgba[1], result.rgba[2],
            result.rgba[3], selection.sourceRgba[0], selection.sourceRgba[1],
            selection.sourceRgba[2], selection.sourceRgba[3], selection.sourceRgba[0] / 255.0F,
            selection.sourceRgba[1] / 255.0F, selection.sourceRgba[2] / 255.0F,
            selection.sourceRgba[3] / 255.0F, selection.sampleU, selection.sampleV,
            selection.sourceSampleX, selection.sourceSampleY, selection.sourcePitch,
            selection.sourceRegionNonzero, static_cast<int>(selection.sampling),
            selection.sourceExtent.width, selection.sourceExtent.height, targetExtent.width,
            targetExtent.height, result.rgba[3] > 0.0F);
}
} // namespace
VulkanGuiCompletedTargetLease::VulkanGuiCompletedTargetLease(VulkanGuiTargetPool* pool,
                                                             VulkanGuiTargetSlotIdentity identity,
                                                             VkExtent2D extent,
                                                             VkFormat format,
                                                             VkImageLayout layout,
                                                             uint64_t contentGeneration,
                                                             uint64_t consumerLeaseIdentity,
                                                             uint64_t navigationMutationIdentity,
                                                             uint64_t inputIdentity,
                                                             uint64_t applicationIteration,
                                                             uint64_t navigationEventWatermark,
                                                             uint64_t watermarkInputIdentity,
                                                             uint64_t watermarkApplicationIteration) noexcept
  : m_pool(pool),
    m_identity(identity),
    m_extent(extent),
    m_format(format),
    m_layout(layout),
    m_contentGeneration(contentGeneration),
    m_consumerLeaseIdentity(consumerLeaseIdentity),
    m_navigationMutationIdentity(navigationMutationIdentity),
    m_inputIdentity(inputIdentity),
    m_applicationIteration(applicationIteration),
    m_navigationEventWatermark(navigationEventWatermark),
    m_watermarkInputIdentity(watermarkInputIdentity),
    m_watermarkApplicationIteration(watermarkApplicationIteration),
    m_active(true)
{
}

bool VulkanGuiCompletedTargetLease::IsValid() const noexcept
{
  return m_pool && m_active && m_pool->FindConsumer(*this) != nullptr;
}

VulkanGuiCompletedTargetLease::~VulkanGuiCompletedTargetLease()
{
  if (m_pool && m_active)
    m_pool->AbandonLease(*this);
}

VulkanGuiCompletedTargetView VulkanGuiCompletedTargetLease::View() const noexcept
{
  return VulkanGuiCompletedTargetView(m_active ? this : nullptr);
}

bool VulkanGuiCompletedTargetView::IsValid() const noexcept
{
  return m_lease && m_lease->m_active && m_lease->m_pool &&
         m_lease->m_pool->FindConsumer(*m_lease) != nullptr &&
         m_lease->m_pool->Find(m_lease->m_identity) != nullptr &&
         m_lease->m_pool->Find(m_lease->m_identity)->target != nullptr;
}

VkImage VulkanGuiCompletedTargetView::Image() const noexcept
{
  if (!IsValid())
    return VK_NULL_HANDLE;
  return m_lease->m_pool->Find(m_lease->m_identity)->target->Image()->Image();
}

VkImageView VulkanGuiCompletedTargetView::ImageView() const noexcept
{
  if (!IsValid())
    return VK_NULL_HANDLE;
  return m_lease->m_pool->Find(m_lease->m_identity)->target->Image()->View();
}

VkExtent2D VulkanGuiCompletedTargetView::Extent() const noexcept
{
  return m_lease ? m_lease->m_extent : VkExtent2D{};
}

VkFormat VulkanGuiCompletedTargetView::Format() const noexcept
{
  return m_lease ? m_lease->m_format : VK_FORMAT_UNDEFINED;
}

VkImageLayout VulkanGuiCompletedTargetView::Layout() const noexcept
{
  return m_lease ? m_lease->m_layout : VK_IMAGE_LAYOUT_UNDEFINED;
}

VkImageUsageFlags VulkanGuiCompletedTargetView::Usage() const noexcept
{
  if (!IsValid())
    return 0;
  return m_lease->m_pool->Find(m_lease->m_identity)->target->Image()->Usage();
}

uint64_t VulkanGuiCompletedTargetView::ImageGeneration() const noexcept
{
  if (!IsValid())
    return 0;
  const auto* target = m_lease->m_pool->Find(m_lease->m_identity)->target.get();
  return target->ImageGeneration();
}

uint64_t VulkanGuiCompletedTargetView::ContentGeneration() const noexcept
{
  return IsValid() ? m_lease->m_contentGeneration : 0;
}

uint64_t VulkanGuiCompletedTargetView::NavigationMutationIdentity() const noexcept
{
  return IsValid() ? m_lease->m_navigationMutationIdentity : 0;
}

uint64_t VulkanGuiCompletedTargetView::InputIdentity() const noexcept
{
  return IsValid() ? m_lease->m_inputIdentity : 0;
}

uint64_t VulkanGuiCompletedTargetView::ApplicationIteration() const noexcept
{
  return IsValid() ? m_lease->m_applicationIteration : 0;
}

uint64_t VulkanGuiCompletedTargetView::NavigationEventWatermark() const noexcept
{
  return IsValid() ? m_lease->m_navigationEventWatermark : 0;
}

uint64_t VulkanGuiCompletedTargetView::WatermarkInputIdentity() const noexcept
{
  return IsValid() ? m_lease->m_watermarkInputIdentity : 0;
}

uint64_t VulkanGuiCompletedTargetView::WatermarkApplicationIteration() const noexcept
{
  return IsValid() ? m_lease->m_watermarkApplicationIteration : 0;
}

KODI::VIDEO::LinearSignalEnvelope VulkanGuiCompletedTargetView::SignalEnvelope() const noexcept
{
  if (!IsValid())
    return KODI::VIDEO::LinearSignalEnvelope::Unknown();
  return VulkanGuiWorkingTargetContract::SignalEnvelope(m_lease->m_identity.targetGeneration);
}

bool VulkanGuiCompletedTargetView::PremultipliedAlpha() const noexcept
{
  return IsValid();
}

VulkanGuiCompletedTargetLease::VulkanGuiCompletedTargetLease(
    VulkanGuiCompletedTargetLease&& other) noexcept
  : m_pool(std::exchange(other.m_pool, nullptr)),
    m_identity(other.m_identity),
    m_extent(other.m_extent),
    m_format(other.m_format),
    m_layout(other.m_layout),
    m_contentGeneration(other.m_contentGeneration),
    m_consumerLeaseIdentity(other.m_consumerLeaseIdentity),
    m_navigationMutationIdentity(other.m_navigationMutationIdentity),
    m_inputIdentity(other.m_inputIdentity),
    m_applicationIteration(other.m_applicationIteration),
    m_navigationEventWatermark(other.m_navigationEventWatermark),
    m_watermarkInputIdentity(other.m_watermarkInputIdentity),
    m_watermarkApplicationIteration(other.m_watermarkApplicationIteration),
    m_active(std::exchange(other.m_active, false))
{
}

VulkanGuiCompletedTargetLease& VulkanGuiCompletedTargetLease::operator=(
    VulkanGuiCompletedTargetLease&& other) noexcept
{
  if (this != &other)
  {
    if (m_pool && m_active)
      m_pool->AbandonLease(*this);
    m_pool = std::exchange(other.m_pool, nullptr);
    m_identity = other.m_identity;
    m_extent = other.m_extent;
    m_format = other.m_format;
    m_layout = other.m_layout;
    m_contentGeneration = other.m_contentGeneration;
    m_consumerLeaseIdentity = other.m_consumerLeaseIdentity;
    m_navigationMutationIdentity = other.m_navigationMutationIdentity;
    m_inputIdentity = other.m_inputIdentity;
    m_applicationIteration = other.m_applicationIteration;
    m_navigationEventWatermark = other.m_navigationEventWatermark;
    m_watermarkInputIdentity = other.m_watermarkInputIdentity;
    m_watermarkApplicationIteration = other.m_watermarkApplicationIteration;
    m_active = std::exchange(other.m_active, false);
  }
  return *this;
}

VulkanGuiTargetPool::VulkanGuiTargetPool(
    std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets,
    VulkanCompletionAuthority& completion,
    GraphicsExecutionContextIdentity executionContext,
    VkExtent2D extent,
    uint64_t poolGeneration,
    VulkanDeferredRetirement* retirement,
    VulkanGuiPixelProbeNativeApi pixelProbeApi)
  : m_completion(&completion),
    m_retirement(retirement),
    m_pixelProbeApi(pixelProbeApi),
    m_executionContext(executionContext),
    m_extent(extent),
    m_poolGeneration(poolGeneration)
{
  if (!m_completion || !m_executionContext.IsValid() || m_poolGeneration == 0 ||
      m_extent.width == 0 || m_extent.height == 0 || targets.empty())
    return;

  m_slots.reserve(targets.size());
  for (auto& target : targets)
  {
    if (!target || target->State() != VulkanOffscreenTargetState::READY || !target->Image() ||
        target->ExecutionContext() != m_executionContext ||
        target->Image()->Extent().width != m_extent.width ||
        target->Image()->Extent().height != m_extent.height ||
        (target->Image()->Layout() != VK_IMAGE_LAYOUT_UNDEFINED &&
         target->Image()->Layout() != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
         target->Image()->Layout() != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) ||
        !VulkanGuiWorkingTargetContract::Matches(*target))
    {
      m_slots.clear();
      return;
    }
    Slot slot;
    slot.consumers.reserve(MAX_CONCURRENT_CONTENT_READERS);
    slot.identity = {m_poolGeneration, m_slots.size(), 0, m_executionContext,
                     target->ImageGeneration()};
    slot.target = std::move(target);
    slot.consumers.clear();
    m_slots.emplace_back(std::move(slot));
  }
}

VulkanGuiTargetPool::~VulkanGuiTargetPool()
{
  for (auto& slot : m_slots)
  {
    if (slot.state == VulkanGuiTargetSlotState::FREE)
    {
      // FREE is the pool's authority that producer and consumer GPU work has
      // retired. A wrapped allocation still needs exact host-side readiness
      // when this pool is permanently destroyed, even with no remaining token.
      // Keep the distinct terminal backend-drain path for retained held images.
      if (!m_terminalDrain && m_retirement && slot.consumers.empty() && !slot.pixelProbe &&
          slot.target && slot.target->State() == VulkanOffscreenTargetState::READY &&
          slot.target->Image() && slot.target->Image()->IsValid() &&
          slot.target->Image()->Layout() == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
          slot.target->m_guiImage && slot.target->m_guiImage->m_backend)
      {
        auto retirement = MakeVulkanOffscreenTargetRetirement(std::move(slot.target));
        static_cast<void>(m_retirement->RetireAlreadyCompleted(std::move(retirement)));
      }
    }
    else if (slot.state != VulkanGuiTargetSlotState::CONTAINED)
      Contain(slot);
  }
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::AcquireForGui(
    VulkanGuiFrameExecutor& executor) noexcept
{
  for (std::size_t i = 0; i < m_slots.size(); ++i)
  {
    auto& slot = m_slots[i];
    if (slot.state != VulkanGuiTargetSlotState::FREE || !slot.target)
      continue;
    const bool isCurrent = m_currentContentSlot && *m_currentContentSlot == i;
    // Keep the published image immutable while its successor is rendered. A
    // single-slot pool remains usable, but necessarily serializes producer and
    // consumer work; the production runtime provisions a front/back pair.
    if (isCurrent && m_slots.size() > 1)
      continue;
    std::optional<KODI::UTILS::FlightGuiNavigationSnapshotIdentity> retiredNavigationSnapshot;
    if (slot.contentValid && slot.navigationSnapshotSelected && slot.target)
      retiredNavigationSnapshot = MakeFlightGuiNavigationSnapshotIdentity(
          VulkanGuiCurrentContentIdentity{
              slot.identity, slot.contentGeneration, slot.target->ImageGeneration(),
              slot.navigationMutationIdentity, slot.inputIdentity, slot.applicationIteration,
              slot.navigationEventWatermark, slot.watermarkInputIdentity,
              slot.watermarkApplicationIteration});
    ++slot.generation;
    slot.identity.slotGeneration = slot.generation;
    const uint64_t imageGeneration = slot.target->ImageGeneration();
    const bool loadExisting = isCurrent && slot.contentValid;
    std::unique_ptr<VulkanOffscreenTarget> target = std::move(slot.target);
    if (!executor.InstallTarget(target, loadExisting, slot.generation))
    {
      slot.target = std::move(target);
      RecordSlotLifecycle(slot, VulkanGuiTargetSlotState::FREE,
                          VulkanGuiTargetSlotState::GUI_OWNED, 0,
                          m_currentContentSlot.value_or(m_slots.size()), slot.contentValid &&
                              slot.target->State() == VulkanOffscreenTargetState::READY,
                          0, static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                       GUI_TARGET_ACQUIRE),
                          VulkanGuiTargetPoolStatus::INVALID_POOL);
      RecordGuiPoolReturn(100, VulkanGuiTargetPoolStatus::INVALID_POOL, &slot.identity,
                          static_cast<uint64_t>(VulkanGuiTargetSlotState::FREE),
                          static_cast<uint64_t>(slot.state), slot.contentGeneration,
                          slot.consumers.size(), slot.guiToken.timelineValue, 100,
                          static_cast<uint64_t>(VulkanGuiFrameExecutorState::READY),
                          static_cast<uint64_t>(executor.State()), 1, 0, false);
      return VulkanGuiTargetPoolStatus::INVALID_POOL;
    }
    slot.state = VulkanGuiTargetSlotState::GUI_OWNED;
    if (retiredNavigationSnapshot && KODI::UTILS::FlightRecorderIsEnabled())
    {
      const auto [outputSubmitted, wsiSubmitted] =
          KODI::UTILS::FlightGuiNavigationSubmissionObservations(*retiredNavigationSnapshot);
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::RETIRE,
          static_cast<uint16_t>((outputSubmitted ? 1U : 0U) | (wsiSubmitted ? 2U : 0U)),
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::
                                    GUI_NAVIGATION_SNAPSHOT_RETIRED),
          {retiredNavigationSnapshot->navigationEventWatermark,
           retiredNavigationSnapshot->watermarkInputIdentity,
           retiredNavigationSnapshot->watermarkApplicationIteration,
           retiredNavigationSnapshot->contentGeneration,
           retiredNavigationSnapshot->targetPoolGeneration,
           retiredNavigationSnapshot->targetSlot,
           retiredNavigationSnapshot->targetSlotGeneration,
           retiredNavigationSnapshot->targetGeneration,
           retiredNavigationSnapshot->imageGeneration,
           retiredNavigationSnapshot->executionContextGeneration,
           slot.identity.slotGeneration, static_cast<uint64_t>(loadExisting)});
    }
    slot.navigationSnapshotSelected = false;
    if (!loadExisting)
      m_fullReconstructionRequest = true;
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-GUI-TARGET phase=PRODUCER_ACQUIRE slot={} slotGeneration={} "
        "targetGeneration={} imageGeneration={} stateBefore={} stateAfter={} "
        "contentValidBefore={} chosenAsCurrentReadable={} fullReconstruction={} "
        "poolGeneration={} extent={}x{} result=ACQUIRED",
        slot.identity.slot, slot.identity.slotGeneration, slot.identity.targetGeneration,
        imageGeneration, static_cast<int>(VulkanGuiTargetSlotState::FREE),
        static_cast<int>(slot.state), slot.contentValid, isCurrent, !loadExisting,
        slot.identity.poolGeneration, m_extent.width, m_extent.height);
    RecordSlotLifecycle(slot, VulkanGuiTargetSlotState::FREE,
                        VulkanGuiTargetSlotState::GUI_OWNED, 0,
                        m_currentContentSlot.value_or(m_slots.size()), false, 0,
                        static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                  GUI_TARGET_ACQUIRE),
                        VulkanGuiTargetPoolStatus::ACQUIRED);
    RecordGuiPoolReturn(101, VulkanGuiTargetPoolStatus::ACQUIRED, &slot.identity,
                        static_cast<uint64_t>(VulkanGuiTargetSlotState::FREE),
                        static_cast<uint64_t>(slot.state), slot.contentGeneration,
                        slot.consumers.size(), slot.guiToken.timelineValue, 101,
                        static_cast<uint64_t>(VulkanGuiTargetSlotState::FREE),
                        static_cast<uint64_t>(slot.state), 2, 2, false);
    return VulkanGuiTargetPoolStatus::ACQUIRED;
  }
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
   for (const auto& slot : m_slots)
   {
    uint64_t dependencyToken = slot.guiToken.IsValid() ? slot.guiToken.timelineValue : 0;
    bool asyncDependency = slot.guiToken.IsValid();
    uint64_t site = 102;
    uint64_t expected = static_cast<uint64_t>(VulkanGuiTargetSlotState::FREE);
    uint64_t observed = static_cast<uint64_t>(slot.state);
    uint64_t nextEdge = 3;
    const bool isCurrent = m_currentContentSlot &&
                           *m_currentContentSlot == static_cast<std::size_t>(&slot - m_slots.data());
    if (slot.state == VulkanGuiTargetSlotState::FREE && !slot.target)
    {
      site = 108;
      expected = 1;
      observed = 0;
      nextEdge = 4;
    }
    else if (slot.state == VulkanGuiTargetSlotState::FREE && isCurrent && m_slots.size() > 1)
    {
      site = 107;
      expected = 0;
      observed = 1;
      nextEdge = 5;
    }
    else if (slot.state == VulkanGuiTargetSlotState::GUI_OWNED)
      nextEdge = 6;
    else if (slot.state == VulkanGuiTargetSlotState::CONSUMER_OWNED)
      nextEdge = 7;
    else if (slot.state == VulkanGuiTargetSlotState::CONTAINED)
      nextEdge = 8;
    for (const auto& consumer : slot.consumers)
    {
      if (consumer.pending)
      {
        asyncDependency = true;
        if (dependencyToken == 0 && consumer.completion.IsValid())
          dependencyToken = consumer.completion.timelineValue;
      }
    }
    RecordGuiPoolReturn(site, VulkanGuiTargetPoolStatus::NO_SLOT_AVAILABLE, &slot.identity,
                        static_cast<uint64_t>(slot.state), static_cast<uint64_t>(slot.state),
                        slot.contentGeneration, slot.consumers.size(), dependencyToken, site,
                        expected, observed, nextEdge, 1, asyncDependency);
   }
   if (m_slots.empty())
     RecordGuiPoolReturn(106, VulkanGuiTargetPoolStatus::NO_SLOT_AVAILABLE, nullptr,
                         0, 0, 0, 0, 0, 106, 1, 0, 3, 0, false);
  }
  return VulkanGuiTargetPoolStatus::NO_SLOT_AVAILABLE;
}

std::optional<VulkanGuiTargetSlotIdentity> VulkanGuiTargetPool::SlotIdentity(
    std::size_t slot) const noexcept
{
  if (slot >= m_slots.size() || !m_slots[slot].target ||
      m_slots[slot].identity.poolGeneration == 0 ||
      !m_slots[slot].identity.executionContext.IsValid() ||
      m_slots[slot].identity.targetGeneration == 0)
    return std::nullopt;
  return m_slots[slot].identity;
}

std::optional<VulkanGuiCompletedTargetLease> VulkanGuiTargetPool::
    AcquireCurrentContentLease() noexcept
{
  const char* reason = "no_completed_content";
  Slot* slot = nullptr;
  if (m_currentContentSlot && *m_currentContentSlot < m_slots.size())
  {
    slot = &m_slots[*m_currentContentSlot];
    if (slot->state != VulkanGuiTargetSlotState::FREE &&
        slot->state != VulkanGuiTargetSlotState::CONSUMER_OWNED &&
        slot->state != VulkanGuiTargetSlotState::CONSUMER_PENDING)
      reason = "slot_not_free";
    else if (!slot->contentValid || !slot->target)
      reason = !slot->contentValid ? "content_not_valid" : "target_absent";
    else if (slot->target->State() != VulkanOffscreenTargetState::READY ||
             slot->target->ExecutionContext() != m_executionContext || !slot->target->Image() ||
             slot->target->Image()->Layout() != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
             !VulkanGuiWorkingTargetContract::Matches(*slot->target))
      reason = "target_contract_invalid";
    else if (m_nextConsumerLeaseIdentity == 0 ||
             m_nextConsumerLeaseIdentity == std::numeric_limits<uint64_t>::max())
      reason = "consumer_lease_identity_exhausted";
    else if (slot->consumers.size() >= MAX_CONCURRENT_CONTENT_READERS)
      reason = "consumer_reader_capacity_exhausted";
    else
    {
      const uint64_t consumerIdentity = m_nextConsumerLeaseIdentity++;
      const auto stateBefore = slot->state;
      const auto consumersBefore = slot->consumers.size();
      const auto currentBefore = m_currentContentSlot.value_or(m_slots.size());
      const bool readyBefore = slot->contentValid && slot->target &&
                               slot->target->State() == VulkanOffscreenTargetState::READY;
      slot->consumers.push_back({consumerIdentity, {}, false, false});
      UpdateConsumerState(*slot);
      RecordSlotLifecycle(*slot, stateBefore, slot->state, consumersBefore, currentBefore,
                          readyBefore, consumerIdentity,
                          static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                    GUI_CONTENT_LEASE_ACQUIRE),
                          VulkanGuiTargetPoolStatus::ACQUIRED);
      RecordConsumerLifecycle(*slot, consumerIdentity, 0,
                              static_cast<uint8_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                       GUI_CONTENT_LEASE_ACQUIRE),
                              false, true, false, false, false, false);
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-GUI-COMPOSITION-INPUT phase=ACQUIRE source=CURRENT_CONTENT "
          "poolGeneration={} slot={} slotGeneration={} targetGeneration={} imageGeneration={} "
          "consumerLease={} consumerCount={} state={} contentValid=true result=ACQUIRED",
          slot->identity.poolGeneration, slot->identity.slot, slot->identity.slotGeneration,
          slot->identity.targetGeneration, slot->target->ImageGeneration(), consumerIdentity,
          slot->consumers.size(), static_cast<int>(slot->state));
      return VulkanGuiCompletedTargetLease(this, slot->identity, m_extent,
                                           slot->target->Image()->Format(),
                                           slot->target->Image()->Layout(),
                                           slot->contentGeneration, consumerIdentity,
                                           slot->navigationMutationIdentity, slot->inputIdentity,
                                           slot->applicationIteration,
                                           slot->navigationEventWatermark,
                                           slot->watermarkInputIdentity,
                                           slot->watermarkApplicationIteration);
    }
  }

  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-GUI-COMPOSITION-INPUT phase=ACQUIRE source=CURRENT_CONTENT "
      "reason={} slot={} slotGeneration={} targetGeneration={} state={} contentValid={} "
      "result=UNAVAILABLE",
      reason, slot ? slot->identity.slot : 0, slot ? slot->identity.slotGeneration : 0,
      slot ? slot->identity.targetGeneration : 0, slot ? static_cast<int>(slot->state) : -1,
      slot ? slot->contentValid : false);
  return std::nullopt;
}

bool VulkanGuiTargetPool::RegisterLibplaceboGuiImage(
    const VulkanGuiCompletedTargetLease& lease, VulkanLibplaceboBackend& backend) noexcept
{
  auto* slot = Find(lease.m_identity);
  const auto* consumer = FindConsumer(lease);
  if (!slot || !consumer || consumer->pending || consumer->completionRecorded ||
      slot->state != VulkanGuiTargetSlotState::CONSUMER_OWNED || !slot->contentValid ||
      slot->contentGeneration == 0 || slot->contentGeneration != lease.m_contentGeneration ||
      !slot->target || slot->target->State() != VulkanOffscreenTargetState::READY ||
      slot->target->ExecutionContext() != m_executionContext ||
      slot->target->ImageGeneration() != slot->identity.targetGeneration ||
      !slot->target->Image() || !slot->target->Image()->IsValid() ||
      lease.m_layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
      slot->target->Image()->Layout() != lease.m_layout ||
      !VulkanGuiWorkingTargetContract::Matches(*slot->target) ||
      slot->guiToken.IsValid() || slot->pixelProbeToken.IsValid() || slot->pixelProbe)
    return false;
  // Existing registration is metadata-only. Do not force unrelated readers to
  // complete before reusing the exact native-held wrapper. New associations
  // still require prior reader retirement, including after backend replacement.
  const bool allowNewRegistration =
      std::none_of(slot->consumers.begin(), slot->consumers.end(),
                   [](const ConsumerUse& use) { return use.pending || use.completionRecorded; });
  return slot->target->RegisterLibplaceboGuiImage(backend, allowNewRegistration);
}

std::optional<VulkanGuiLibplaceboReadAccess> VulkanGuiTargetPool::BeginLibplaceboRead(
    VulkanGuiCompletedTargetLease&& lease, VulkanLibplaceboBackend& backend) noexcept
{
  if (!m_completion || !lease.IsValid() || !RegisterLibplaceboGuiImage(lease, backend))
    return std::nullopt;
  auto* slot = Find(lease.m_identity);
  if (!slot || !slot->target || !slot->target->m_guiImage ||
      !backend.ReleaseGuiImage(slot->target->m_guiImage, *m_completion))
    return std::nullopt;

  return VulkanGuiLibplaceboReadAccess(*this, std::move(lease), backend,
                                       slot->target->m_guiImage);
}

bool VulkanGuiTargetPool::HasCurrentContent() const noexcept
{
  if (!m_currentContentSlot || *m_currentContentSlot >= m_slots.size())
    return false;
  const auto& slot = m_slots[*m_currentContentSlot];
  const bool readableState = slot.state == VulkanGuiTargetSlotState::FREE ||
                             slot.state == VulkanGuiTargetSlotState::CONSUMER_OWNED ||
                             slot.state == VulkanGuiTargetSlotState::CONSUMER_PENDING;
  return readableState && slot.contentValid && slot.target &&
         slot.target->State() == VulkanOffscreenTargetState::READY &&
         slot.target->ExecutionContext() == m_executionContext && slot.target->Image() &&
         slot.target->Image()->Layout() == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
         VulkanGuiWorkingTargetContract::Matches(*slot.target);
}

bool VulkanGuiTargetPool::HasQualifiedGuiOnlyContent() const noexcept
{
  return !m_fullReconstructionRequest && HasCurrentContent() &&
         m_slots[*m_currentContentSlot].guiOnlyClearPolicy;
}

std::optional<VulkanGuiCurrentContentIdentity>
VulkanGuiTargetPool::CurrentContentIdentity() const noexcept
{
  if (!HasCurrentContent() || !m_currentContentSlot || *m_currentContentSlot >= m_slots.size())
    return std::nullopt;
  const auto& slot = m_slots[*m_currentContentSlot];
  VulkanGuiCurrentContentIdentity identity{slot.identity, slot.contentGeneration,
                                           slot.target->ImageGeneration(),
                                           slot.navigationMutationIdentity, slot.inputIdentity,
                                           slot.applicationIteration,
                                           slot.navigationEventWatermark,
                                           slot.watermarkInputIdentity,
                                           slot.watermarkApplicationIteration};
  return identity.IsValid() ? std::optional{identity} : std::nullopt;
}

std::optional<VulkanGuiSubtitlePublication> VulkanGuiTargetPool::CurrentSubtitlePublication()
    const noexcept
{
  if (m_fullReconstructionRequest)
    return std::nullopt;
  const auto identity = CurrentContentIdentity();
  if (!identity)
    return std::nullopt;
  const auto& subtitle = m_slots[identity->target.slot].subtitleContent;
  if (!subtitle || !subtitle->IsValid())
    return std::nullopt;
  return VulkanGuiSubtitlePublication{*identity, *subtitle};
}

bool VulkanGuiTargetPool::HasCurrentSubtitleContent(
    VulkanGuiSubtitleContentStamp required) const noexcept
{
  const auto current = CurrentSubtitlePublication();
  return required.IsValid() && current && current->subtitle == required;
}

bool VulkanGuiTargetPool::HasDefinedContent() const noexcept
{
  if (!m_currentContentSlot || *m_currentContentSlot >= m_slots.size())
    return false;
  const auto& slot = m_slots[*m_currentContentSlot];
  return slot.contentValid && slot.state != VulkanGuiTargetSlotState::CONTAINED && slot.target &&
         slot.target->State() == VulkanOffscreenTargetState::READY &&
         slot.target->ExecutionContext() == m_executionContext && slot.target->Image() &&
         slot.target->Image()->Layout() == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
         VulkanGuiWorkingTargetContract::Matches(*slot.target);
}

bool VulkanGuiTargetPool::ConsumeFullReconstructionRequest() noexcept
{
  return std::exchange(m_fullReconstructionRequest, false);
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::ContainGuiFrame(
    const VulkanGuiFrameExecutor& executor, const VulkanGuiFrameTransaction& transaction) noexcept
{
  if (!executor.IsContainedTransaction(transaction))
    return VulkanGuiTargetPoolStatus::INVALID_LEASE;
  for (auto& slot : m_slots)
  {
    if (slot.state != VulkanGuiTargetSlotState::GUI_PENDING || slot.target || slot.pixelProbe ||
        !slot.consumers.empty() || slot.identity.executionContext != transaction.executionContext ||
        slot.identity.targetGeneration != transaction.targetGeneration ||
        slot.guiSequence != transaction.sequence || slot.guiToken != transaction.completionToken)
      continue;

    // The executor owns the submitted target and has already transferred it and
    // its dependencies into exact deferred retirement (or terminal containment).
    // Only the pool's producer reservation is discharged here; never publish it.
    Contain(slot);
    slot.contentValid = false;
    return VulkanGuiTargetPoolStatus::CONTAINED;
  }
  return VulkanGuiTargetPoolStatus::INVALID_LEASE;
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::CompleteGuiFrame(
    VulkanGuiFrameExecutor& executor,
    const VulkanGuiFrameTransaction& transaction,
    bool materializationComplete,
    std::optional<VulkanGuiCompletedTargetLease>& lease,
    const VulkanGuiPixelProbeSelection* pixelProbeSelection) noexcept
{
  auto returnAt = [&](uint64_t site, VulkanGuiTargetPoolStatus status, const Slot* slot,
                      uint64_t stateBefore, uint64_t predicate, uint64_t expected,
                      uint64_t observed, uint64_t nextEdge, uint16_t availability,
                      bool asynchronous)
  {
    RecordGuiPoolReturn(site, status, slot ? &slot->identity : nullptr, stateBefore,
                        slot ? static_cast<uint64_t>(slot->state) : 0,
                        slot ? slot->contentGeneration : 0,
                        slot ? slot->consumers.size() : 0,
                        slot ? slot->guiToken.timelineValue : transaction.completionToken.timelineValue,
                        predicate, expected, observed, nextEdge, availability, asynchronous);
    return status;
  };
  if (lease)
  {
    // A caller can move the lease out of its optional while leaving the optional
    // engaged. Such a moved-from lease no longer owns a slot and is safe to
    // clear; only an active lease needs the pool's exact unconsumed-release path.
    if (lease->IsValid())
    {
      const auto released = ReleaseUnconsumed(*lease);
      if (released != VulkanGuiTargetPoolStatus::ACQUIRED)
        return returnAt(200, VulkanGuiTargetPoolStatus::INVALID_LEASE, nullptr, 0, 200,
                        static_cast<uint64_t>(VulkanGuiTargetPoolStatus::ACQUIRED),
                        static_cast<uint64_t>(released), 1, 0, false);
    }
    lease.reset();
  }
  for (std::size_t i = 0; i < m_slots.size(); ++i)
  {
    auto& slot = m_slots[i];
    const auto previousState = slot.state;
    const auto consumersBefore = slot.consumers.size();
    const auto currentBefore = m_currentContentSlot.value_or(m_slots.size());
    const bool readyBefore = slot.contentValid && slot.target &&
                             slot.target->State() == VulkanOffscreenTargetState::READY;
    const auto slotStateBefore = static_cast<uint64_t>(previousState);
    if (slot.state != VulkanGuiTargetSlotState::GUI_OWNED &&
        slot.state != VulkanGuiTargetSlotState::GUI_PENDING)
      continue;
    if (slot.identity.executionContext != transaction.executionContext ||
        slot.identity.targetGeneration != transaction.targetGeneration)
      continue;
    if (slot.pixelProbe)
    {
      if (!slot.target || !slot.pixelProbeSelection)
      {
        Contain(slot);
        return returnAt(201, VulkanGuiTargetPoolStatus::CONTAINED, &slot, slotStateBefore,
                        201, 1, 0, 2, 0, false);
      }
      const auto result =
          slot.pixelProbe->Poll(*slot.target, *slot.target->m_commandPool, m_executionContext);
      if (result.status == VulkanGuiPixelProbeStatus::PENDING)
      {
        RecordSlotLifecycle(slot, previousState, slot.state, consumersBefore, currentBefore,
                            readyBefore, 0,
                            static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                      GUI_TARGET_RECONCILE_PENDING),
                            VulkanGuiTargetPoolStatus::PIXEL_PROBE_PENDING);
        return returnAt(202, VulkanGuiTargetPoolStatus::PIXEL_PROBE_PENDING, &slot,
                        slotStateBefore, 202,
                        static_cast<uint64_t>(VulkanGuiPixelProbeStatus::COMPLETE),
                        static_cast<uint64_t>(result.status), 3, 1, true);
      }
      if (result.status == VulkanGuiPixelProbeStatus::COMPLETION_FAILED && slot.target &&
          slot.target->State() == VulkanOffscreenTargetState::TRANSITION_PENDING)
      {
        CLog::Log(LOGERROR,
                  "VULKAN-GUI-PIXEL-PROBE phase=UNRESOLVED poolGeneration={} slot={} "
                  "slotGeneration={} targetGeneration={} imageGeneration={} completionToken={} "
                  "reason=completion_evidence_unavailable; target_remains_unpublished",
                  slot.identity.poolGeneration, slot.identity.slot, slot.identity.slotGeneration,
                  slot.identity.targetGeneration, slot.target->ImageGeneration(),
                  slot.pixelProbeToken.timelineValue);
        return returnAt(203, VulkanGuiTargetPoolStatus::PIXEL_PROBE_PENDING, &slot,
                        slotStateBefore, 203,
                        static_cast<uint64_t>(VulkanGuiPixelProbeStatus::COMPLETE),
                        static_cast<uint64_t>(result.status), 3, 1, true);
      }
      if (result.status != VulkanGuiPixelProbeStatus::COMPLETE)
      {
        CLog::Log(LOGERROR,
                  "VULKAN-GUI-PIXEL-PROBE phase=CONTAIN poolGeneration={} slot={} "
                  "slotGeneration={} targetGeneration={} imageGeneration={} completionToken={} "
                  "reason=completion_not_proven",
                  slot.identity.poolGeneration, slot.identity.slot, slot.identity.slotGeneration,
                  slot.identity.targetGeneration, slot.target->ImageGeneration(),
                  slot.pixelProbeToken.timelineValue);
        Contain(slot);
        return returnAt(204, VulkanGuiTargetPoolStatus::CONTAINED, &slot, slotStateBefore,
                        204, static_cast<uint64_t>(VulkanGuiPixelProbeStatus::COMPLETE),
                        static_cast<uint64_t>(result.status), 4, 0, false);
      }
      LogPixelProbeResult(slot.identity, *slot.target, m_extent, *slot.pixelProbeSelection, result);
      slot.pixelProbe.reset();
      slot.pixelProbeSelection.reset();
      slot.pixelProbeToken = {};
      slot.guiToken = {};
    }
    else
    {
      auto completed = executor.TakeCompletedTarget();
      if (!completed || !completed->IsValid() ||
          completed->targetGeneration != slot.identity.targetGeneration)
      {
        Contain(slot);
        return returnAt(205, VulkanGuiTargetPoolStatus::CONTAINED, &slot, slotStateBefore,
                        205, 1, 0, 4, 0, false);
      }
      // Take provenance from the executor's completed transaction, not the
      // caller-supplied transaction or a later observation of subtitle state.
      // Pending pixel-probe transfer and incomplete frames remain unreadable.
      slot.subtitleContent = completed->subtitleContent;
      slot.target = std::move(completed->target);
      if (KODI::UTILS::FlightRecorderIsEnabled())
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::COMPLETE,
            1, static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_TARGET_WORK_COMPLETED),
            {KODI::UTILS::NextFlightDiagnosticIdentity(),
             KODI::UTILS::CurrentFlightApplicationIteration(), slot.identity.poolGeneration,
             slot.identity.slot, slot.identity.slotGeneration, slot.identity.targetGeneration,
             slot.contentGeneration, slot.guiToken.timelineValue,
             slot.guiToken.executionContext.contextGeneration,
             slot.target ? slot.target->ImageGeneration() : 0,
             static_cast<uint64_t>(previousState), static_cast<uint64_t>(slot.state)});
      slot.guiToken = {};
    }
    if (!materializationComplete)
    {
      slot.contentValid = false;
      if (m_currentContentSlot && *m_currentContentSlot == i)
        m_currentContentSlot.reset();
      slot.consumers.clear();
      slot.state = VulkanGuiTargetSlotState::FREE;
      RecordSlotLifecycle(slot, previousState, VulkanGuiTargetSlotState::FREE,
                          consumersBefore, currentBefore, readyBefore, 0,
                          static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                    GUI_TARGET_COMPLETE),
                          VulkanGuiTargetPoolStatus::CONTENT_INCOMPLETE);
      return returnAt(206, VulkanGuiTargetPoolStatus::CONTENT_INCOMPLETE, &slot,
                      slotStateBefore, 206, 1, 0, 5, 2, false);
    }
    if (!m_pixelProbeAttempted && VulkanGuiPixelProbeEnabled() && pixelProbeSelection &&
        pixelProbeSelection->targetGeneration == slot.identity.targetGeneration)
    {
      m_pixelProbeAttempted = true;
      std::unique_ptr<VulkanGuiPixelProbe> probe{new (std::nothrow) VulkanGuiPixelProbe};
      if (!probe)
      {
        CLog::Log(LOGERROR, "VULKAN-GUI-PIXEL-PROBE phase=SKIP reason=probe_allocation_failed; "
                            "publishing normal completed target");
      }
      else
      {
        const auto result = probe->Read(*slot.target, *slot.target->m_commandPool, *m_completion,
                                        m_executionContext, pixelProbeSelection->x,
                                        pixelProbeSelection->y, 1'000'000'000ULL, m_pixelProbeApi);
        if (result.submissionAttempted)
        {
          CLog::Log(
              LOGINFO,
              "VULKAN-GUI-PIXEL-PROBE phase=SUBMIT poolGeneration={} slot={} "
              "slotGeneration={} targetGeneration={} imageGeneration={} "
              "frameSequence={} targetFrameGeneration={} itemOrdinal={} region=({}, {}, 1, 1) "
              "completionToken={} status={}",
              slot.identity.poolGeneration, slot.identity.slot, slot.identity.slotGeneration,
              slot.identity.targetGeneration, slot.target->ImageGeneration(),
              pixelProbeSelection->frameSequence, pixelProbeSelection->targetFrameGeneration,
              pixelProbeSelection->itemOrdinal, pixelProbeSelection->x, pixelProbeSelection->y,
              result.token.timelineValue, static_cast<int>(result.status));
        }
        if (result.status == VulkanGuiPixelProbeStatus::PENDING)
        {
          slot.guiToken = result.token;
          slot.pixelProbeToken = result.token;
          slot.pixelProbeSelection = *pixelProbeSelection;
          slot.pixelProbe = std::move(probe);
          return returnAt(207, VulkanGuiTargetPoolStatus::PIXEL_PROBE_PENDING, &slot,
                          slotStateBefore, 207,
                          static_cast<uint64_t>(VulkanGuiPixelProbeStatus::COMPLETE),
                          static_cast<uint64_t>(result.status), 3, 1, true);
        }
        if (result.status == VulkanGuiPixelProbeStatus::COMPLETE)
        {
          LogPixelProbeResult(slot.identity, *slot.target, m_extent, *pixelProbeSelection, result);
        }
        else if (result.status == VulkanGuiPixelProbeStatus::COMPLETION_FAILED &&
                 slot.target->State() == VulkanOffscreenTargetState::TRANSITION_PENDING)
        {
          slot.guiToken = result.token;
          slot.pixelProbeToken = result.token;
          slot.pixelProbeSelection = *pixelProbeSelection;
          slot.pixelProbe = std::move(probe);
          CLog::Log(LOGERROR,
                    "VULKAN-GUI-PIXEL-PROBE phase=UNRESOLVED poolGeneration={} slot={} "
                    "slotGeneration={} targetGeneration={} imageGeneration={} completionToken={} "
                    "reason=completion_evidence_unavailable; target_remains_unpublished",
                    slot.identity.poolGeneration, slot.identity.slot, slot.identity.slotGeneration,
                    slot.identity.targetGeneration, slot.target->ImageGeneration(),
                    result.token.timelineValue);
          return returnAt(208, VulkanGuiTargetPoolStatus::PIXEL_PROBE_PENDING, &slot,
                          slotStateBefore, 208,
                          static_cast<uint64_t>(VulkanGuiPixelProbeStatus::COMPLETE),
                          static_cast<uint64_t>(result.status), 3, 1, true);
        }
        else if (result.status == VulkanGuiPixelProbeStatus::SUBMISSION_UNCERTAIN ||
                 result.status == VulkanGuiPixelProbeStatus::COMPLETION_FAILED ||
                 result.status == VulkanGuiPixelProbeStatus::DEVICE_LOST)
        {
          slot.guiToken = result.token;
          slot.pixelProbeToken = result.token;
          slot.pixelProbeSelection = *pixelProbeSelection;
          slot.pixelProbe = std::move(probe);
          CLog::Log(LOGERROR,
                    "VULKAN-GUI-PIXEL-PROBE phase=CONTAIN poolGeneration={} slot={} "
                    "slotGeneration={} targetGeneration={} imageGeneration={} frameSequence={} "
                    "itemOrdinal={} completionToken={} reason={}",
                    slot.identity.poolGeneration, slot.identity.slot, slot.identity.slotGeneration,
                    slot.identity.targetGeneration, slot.target->ImageGeneration(),
                    pixelProbeSelection->frameSequence, pixelProbeSelection->itemOrdinal,
                    result.token.timelineValue,
                    result.status == VulkanGuiPixelProbeStatus::DEVICE_LOST ? "device_lost"
                    : result.status == VulkanGuiPixelProbeStatus::COMPLETION_FAILED
                        ? "completion_not_proven"
                        : "submission_evidence_uncertain");
          Contain(slot);
          return returnAt(209, VulkanGuiTargetPoolStatus::CONTAINED, &slot, slotStateBefore,
                          209, static_cast<uint64_t>(VulkanGuiPixelProbeStatus::COMPLETE),
                          static_cast<uint64_t>(result.status), 4, 0, false);
        }
        else
        {
          CLog::Log(LOGERROR,
                    "VULKAN-GUI-PIXEL-PROBE phase=SKIP poolGeneration={} slot={} "
                    "targetGeneration={} reason=pre_submit_or_observation_failure; "
                    "publishing normal completed target",
                    slot.identity.poolGeneration, slot.identity.slot,
                    slot.identity.targetGeneration);
        }
      }
    }
    if (m_nextContentGeneration == std::numeric_limits<uint64_t>::max())
    {
      Contain(slot);
      return returnAt(210, VulkanGuiTargetPoolStatus::CONTAINED, &slot, slotStateBefore,
                      210, 1, 0, 4, 0, false);
    }
    const uint64_t previousContentGeneration = slot.contentGeneration;
    slot.contentGeneration = m_nextContentGeneration++;
    slot.guiOnlyClearPolicy = transaction.guiOnlyClearPolicy;
    slot.navigationMutationIdentity = transaction.navigationMutationIdentity;
    slot.inputIdentity = transaction.inputIdentity;
    slot.applicationIteration = transaction.applicationIteration;
    slot.navigationCoalescedFromMutationIdentity =
        transaction.navigationCoalescedFromMutationIdentity;
    slot.navigationCoalescedMutationCount = transaction.navigationCoalescedMutationCount;
    slot.navigationEventWatermark = transaction.navigationEventWatermark;
    slot.watermarkInputIdentity = transaction.watermarkInputIdentity;
    slot.watermarkApplicationIteration = transaction.watermarkApplicationIteration;
    if (KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE, 1,
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_CONTENT_GENERATION_COMPLETED),
          {KODI::UTILS::NextFlightDiagnosticIdentity(),
           slot.applicationIteration, slot.inputIdentity, slot.identity.poolGeneration,
           slot.identity.slot, slot.identity.targetGeneration, previousContentGeneration,
           slot.contentGeneration, slot.target->ImageGeneration(),
           slot.navigationMutationIdentity,
           slot.identity.slotGeneration, 0});
    if (KODI::UTILS::FlightRecorderIsEnabled() && slot.navigationMutationIdentity)
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE, 1,
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::
                                    GUI_CONTENT_NAVIGATION_MATERIALIZED),
          {KODI::UTILS::NextFlightDiagnosticIdentity(), slot.guiSequence,
           slot.navigationMutationIdentity, slot.inputIdentity, slot.applicationIteration,
           slot.navigationCoalescedFromMutationIdentity,
           slot.navigationCoalescedMutationCount, slot.identity.poolGeneration,
           slot.identity.slot, slot.identity.slotGeneration, slot.identity.targetGeneration,
           slot.contentGeneration});
    const VulkanGuiCurrentContentIdentity completedGuiIdentity{
        slot.identity, slot.contentGeneration, slot.target->ImageGeneration(),
        slot.navigationMutationIdentity, slot.inputIdentity, slot.applicationIteration,
        slot.navigationEventWatermark, slot.watermarkInputIdentity,
        slot.watermarkApplicationIteration};
    const bool sampledNavigationContent =
        KODI::UTILS::FlightGuiNavigationSnapshotTraceEnabled() && slot.navigationEventWatermark &&
        KODI::UTILS::ShouldRecordFlightGuiNavigationSample(
            KODI::UTILS::FlightGuiNavigationTraceStage::GUI_CONTENT,
            slot.navigationEventWatermark);
    const bool inspectNavigationSnapshot =
        sampledNavigationContent && KODI::UTILS::FlightGuiNavigationSnapshotTraceEnabled();
    const auto snapshotSelection =
        inspectNavigationSnapshot
            ? KODI::UTILS::SelectFlightGuiNavigationSnapshot(
                  MakeFlightGuiNavigationSnapshotIdentity(completedGuiIdentity))
            : KODI::UTILS::FlightGuiNavigationSnapshotSelection::INVALID;
    slot.navigationSnapshotSelected =
        snapshotSelection == KODI::UTILS::FlightGuiNavigationSnapshotSelection::SELECTED;
    if (snapshotSelection == KODI::UTILS::FlightGuiNavigationSnapshotSelection::SELECTED)
    {
      const auto selected = MakeFlightGuiNavigationSnapshotIdentity(completedGuiIdentity);
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::SELECT,
          1, static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::
                                       GUI_NAVIGATION_SNAPSHOT_SELECTED),
          {selected.navigationEventWatermark, selected.watermarkInputIdentity,
           selected.watermarkApplicationIteration, selected.contentGeneration,
           selected.targetPoolGeneration, selected.targetSlot,
           selected.targetSlotGeneration, selected.targetGeneration,
           selected.imageGeneration, selected.executionContextGeneration,
           slot.navigationMutationIdentity, slot.guiSequence});
    }
    else if (snapshotSelection == KODI::UTILS::FlightGuiNavigationSnapshotSelection::ADVANCED)
    {
      const auto current = MakeFlightGuiNavigationSnapshotIdentity(completedGuiIdentity);
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(snapshotSelection),
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::
                                    GUI_NAVIGATION_SNAPSHOT_ADVANCED),
          {current.navigationEventWatermark, current.watermarkInputIdentity,
           current.watermarkApplicationIteration, current.contentGeneration,
           current.targetPoolGeneration, current.targetSlot,
           current.targetSlotGeneration, current.targetGeneration,
           current.imageGeneration, current.executionContextGeneration,
           slot.navigationMutationIdentity, slot.guiSequence});
    }
    else if (snapshotSelection ==
             KODI::UTILS::FlightGuiNavigationSnapshotSelection::CAPACITY_EXHAUSTED)
    {
      const auto current = MakeFlightGuiNavigationSnapshotIdentity(completedGuiIdentity);
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::REJECT,
          static_cast<uint16_t>(snapshotSelection),
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::
                                    GUI_NAVIGATION_SNAPSHOT_SELECTED),
          {current.navigationEventWatermark, current.watermarkInputIdentity,
           current.watermarkApplicationIteration, current.contentGeneration,
           current.targetPoolGeneration, current.targetSlot,
           current.targetSlotGeneration, current.targetGeneration,
           current.imageGeneration, current.executionContextGeneration,
           KODI::UTILS::FlightGuiNavigationSnapshotTracker::MAX_SNAPSHOTS, 0});
    }
    if (sampledNavigationContent &&
        (snapshotSelection == KODI::UTILS::FlightGuiNavigationSnapshotSelection::SELECTED ||
         !KODI::UTILS::FlightGuiNavigationSnapshotTraceEnabled()))
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE, 1,
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_NAVIGATION_CONTENT),
          {slot.navigationEventWatermark, slot.watermarkInputIdentity,
           slot.watermarkApplicationIteration, slot.guiSequence,
           slot.identity.poolGeneration, slot.identity.slot, slot.identity.slotGeneration,
           slot.identity.targetGeneration, slot.contentGeneration,
           slot.target->ImageGeneration(), slot.guiToken.timelineValue,
           slot.navigationMutationIdentity});
    slot.contentValid = true;
    KODI::UTILS::ClearCurrentFlightGuiNavigationProvenanceIfMatches(
        slot.navigationMutationIdentity);
    const auto previousCurrent = m_currentContentSlot;
    m_currentContentSlot = i;
    const auto stateBeforeComplete = slot.state;
    const auto readersBefore = slot.consumers.size();
    slot.state = VulkanGuiTargetSlotState::GUI_COMPLETE;
    RecordSlotLifecycle(slot, stateBeforeComplete, VulkanGuiTargetSlotState::GUI_COMPLETE,
                        readersBefore, previousCurrent.value_or(m_slots.size()), readyBefore, 0,
                        static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                  GUI_TARGET_COMPLETE),
                        VulkanGuiTargetPoolStatus::ACQUIRED);
    if (m_nextConsumerLeaseIdentity == 0 ||
        slot.consumers.size() >= MAX_CONCURRENT_CONTENT_READERS ||
        m_nextConsumerLeaseIdentity == std::numeric_limits<uint64_t>::max())
    {
      Contain(slot);
      return returnAt(211, VulkanGuiTargetPoolStatus::CONTAINED, &slot, slotStateBefore,
                      211, std::numeric_limits<uint64_t>::max(), m_nextContentGeneration,
                      4, 0, false);
    }
    const uint64_t consumerIdentity = m_nextConsumerLeaseIdentity++;
    slot.consumers.push_back({consumerIdentity, {}, false, false});
    lease = VulkanGuiCompletedTargetLease(this, slot.identity, m_extent,
                                          slot.target->Image()->Format(),
                                          slot.target->Image()->Layout(), slot.contentGeneration,
                                          consumerIdentity, slot.navigationMutationIdentity,
                                          slot.inputIdentity, slot.applicationIteration,
                                          slot.navigationEventWatermark,
                                          slot.watermarkInputIdentity,
                                          slot.watermarkApplicationIteration);
    UpdateConsumerState(slot);
    RecordConsumerLifecycle(slot, consumerIdentity, 0,
                            static_cast<uint8_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                     GUI_CONTENT_LEASE_ACQUIRE),
                            false, true, false, false, false, false);
    RecordSlotLifecycle(slot, VulkanGuiTargetSlotState::GUI_COMPLETE,
                        VulkanGuiTargetSlotState::CONSUMER_OWNED, readersBefore,
                        previousCurrent.value_or(m_slots.size()), false, consumerIdentity,
                        static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                  GUI_CONTENT_LEASE_ACQUIRE),
                        VulkanGuiTargetPoolStatus::ACQUIRED);
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-GUI-TARGET phase=PUBLISH_COMPLETE slot={} slotGeneration={} "
        "targetGeneration={} imageGeneration={} previousReadableSlot={} newReadableSlot={} "
        "poolGeneration={} extent={}x{} contentValid=true consumerLease={} readers={}",
        slot.identity.slot, slot.identity.slotGeneration, slot.identity.targetGeneration,
        slot.target->ImageGeneration(), previousCurrent ? *previousCurrent : m_slots.size(), i,
        slot.identity.poolGeneration, m_extent.width, m_extent.height, consumerIdentity,
        slot.consumers.size());
    if (KODI::UTILS::CAUSAL::Enabled())
    {
      // Record immutable completed provenance, after successful publication/lease admission.
      // A missing stamp means unknown provenance, not proof that subtitles are absent.
      const auto& stamp = slot.subtitleContent;
      KODI::UTILS::CAUSAL::Record(KODI::UTILS::CAUSAL::SUBTITLE_PUBLICATION,
          KODI::UTILS::FlightEvent::COMPLETE, stamp.has_value(),
          {KODI::UTILS::CurrentFlightApplicationIteration(), slot.identity.poolGeneration,
           slot.identity.slot, slot.identity.slotGeneration, slot.identity.targetGeneration,
           slot.contentGeneration, slot.target->ImageGeneration(),
           stamp ? stamp->playbackEpoch : 0, stamp ? stamp->revision : 0,
           slot.identity.executionContext.contextGeneration, slot.applicationIteration,
           slot.guiSequence});
    }
    m_fullReconstructionRequest = false;
    return returnAt(213, VulkanGuiTargetPoolStatus::ACQUIRED, &slot, slotStateBefore,
                    213, 1, 1, 6, 2, false);
  }
  return returnAt(214, VulkanGuiTargetPoolStatus::INVALID_LEASE, nullptr, 0, 214,
                  static_cast<uint64_t>(VulkanGuiTargetPoolStatus::ACQUIRED),
                  static_cast<uint64_t>(VulkanGuiTargetPoolStatus::INVALID_LEASE), 1, 0, false);
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::MarkGuiPending(
    const VulkanGuiFrameTransaction& transaction) noexcept
{
  for (auto& slot : m_slots)
  {
    if (slot.state == VulkanGuiTargetSlotState::GUI_OWNED &&
        slot.identity.executionContext == transaction.executionContext &&
        slot.identity.targetGeneration == transaction.targetGeneration)
    {
      const auto previous = slot.state;
      const auto consumers = slot.consumers.size();
      const auto current = m_currentContentSlot.value_or(m_slots.size());
      const bool ready = slot.contentValid && slot.target &&
                         slot.target->State() == VulkanOffscreenTargetState::READY;
      slot.state = VulkanGuiTargetSlotState::GUI_PENDING;
      slot.guiToken = transaction.completionToken;
      slot.navigationMutationIdentity = transaction.navigationMutationIdentity;
      slot.inputIdentity = transaction.inputIdentity;
      slot.applicationIteration = transaction.applicationIteration;
      slot.navigationCoalescedFromMutationIdentity =
          transaction.navigationCoalescedFromMutationIdentity;
      slot.navigationCoalescedMutationCount = transaction.navigationCoalescedMutationCount;
      slot.navigationEventWatermark = transaction.navigationEventWatermark;
      slot.watermarkInputIdentity = transaction.watermarkInputIdentity;
      slot.watermarkApplicationIteration = transaction.watermarkApplicationIteration;
      slot.guiSequence = transaction.sequence;
      if (KODI::UTILS::FlightRecorderIsEnabled())
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::SUBMIT,
            1, static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_TARGET_WORK_SUBMITTED),
            {KODI::UTILS::NextFlightDiagnosticIdentity(),
             transaction.applicationIteration,
             transaction.navigationMutationIdentity,
             transaction.inputIdentity, slot.identity.poolGeneration,
             slot.identity.slot, slot.identity.slotGeneration, slot.identity.targetGeneration,
             slot.contentGeneration, transaction.recording.instance.value,
             transaction.completionToken.timelineValue,
             transaction.executionContext.contextGeneration});
      if (KODI::UTILS::FlightRecorderIsEnabled() && transaction.navigationMutationIdentity)
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE, 1,
            static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::
                                      GUI_TARGET_NAVIGATION_SNAPSHOT_BOUND),
            {KODI::UTILS::NextFlightDiagnosticIdentity(), transaction.sequence,
             transaction.navigationMutationIdentity, transaction.inputIdentity,
             transaction.applicationIteration,
             transaction.navigationCoalescedFromMutationIdentity,
             transaction.navigationCoalescedMutationCount, slot.identity.poolGeneration,
             slot.identity.slot, slot.identity.slotGeneration, slot.identity.targetGeneration,
             transaction.completionToken.timelineValue});
      RecordSlotLifecycle(slot, previous, VulkanGuiTargetSlotState::GUI_PENDING, consumers,
                          current, ready, 0,
                          static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                    GUI_TARGET_MARK_PENDING),
                          VulkanGuiTargetPoolStatus::ACQUIRED);
      RecordGuiPoolReturn(300, VulkanGuiTargetPoolStatus::ACQUIRED, &slot.identity,
                          static_cast<uint64_t>(previous), static_cast<uint64_t>(slot.state),
                          slot.contentGeneration, consumers, transaction.completionToken.timelineValue,
                          300, static_cast<uint64_t>(VulkanGuiTargetSlotState::GUI_OWNED),
                          static_cast<uint64_t>(slot.state), 1, 2, false);
      return VulkanGuiTargetPoolStatus::ACQUIRED;
    }
  }
  RecordGuiPoolReturn(301, VulkanGuiTargetPoolStatus::INVALID_LEASE, nullptr, 0, 0, 0, 0,
                      transaction.completionToken.timelineValue, 301,
                      transaction.targetGeneration, 0, 2, 0, false);
  return VulkanGuiTargetPoolStatus::INVALID_LEASE;
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::CancelGuiFrame(VulkanGuiFrameExecutor& executor,
                                                              bool invalidateContent) noexcept
{
  for (auto& slot : m_slots)
  {
    if (slot.state != VulkanGuiTargetSlotState::GUI_OWNED)
      continue;
    if (!executor.CancelFrame())
    {
      const auto stateBefore = slot.state;
      Contain(slot);
      RecordGuiPoolReturn(302, VulkanGuiTargetPoolStatus::CONTAINED, &slot.identity,
                          static_cast<uint64_t>(stateBefore),
                          static_cast<uint64_t>(slot.state), slot.contentGeneration,
                          slot.consumers.size(), slot.guiToken.timelineValue, 302, 1, 0,
                          3, 0, false);
      return VulkanGuiTargetPoolStatus::CONTAINED;
    }
    const auto previous = slot.state;
    const auto consumers = slot.consumers.size();
    const auto current = m_currentContentSlot.value_or(m_slots.size());
    const bool ready = slot.contentValid && slot.target &&
                       slot.target->State() == VulkanOffscreenTargetState::READY;
    auto target = executor.TakeReadyTarget();
    if (!target)
    {
      const auto stateBefore = slot.state;
      Contain(slot);
      RecordGuiPoolReturn(303, VulkanGuiTargetPoolStatus::CONTAINED, &slot.identity,
                          static_cast<uint64_t>(stateBefore),
                          static_cast<uint64_t>(slot.state), slot.contentGeneration,
                          slot.consumers.size(), slot.guiToken.timelineValue, 303, 1, 0,
                          3, 0, false);
      return VulkanGuiTargetPoolStatus::CONTAINED;
    }
    slot.target = std::move(target);
    slot.guiToken = {};
    if (invalidateContent)
    {
      slot.contentValid = false;
      if (m_currentContentSlot &&
          *m_currentContentSlot == static_cast<std::size_t>(&slot - m_slots.data()))
        m_currentContentSlot.reset();
    }
    slot.state = VulkanGuiTargetSlotState::FREE;
    RecordSlotLifecycle(slot, previous, VulkanGuiTargetSlotState::FREE, consumers, current,
                        ready, 0,
                        static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                  GUI_TARGET_CANCEL),
                        VulkanGuiTargetPoolStatus::ACQUIRED);
    RecordGuiPoolReturn(304, VulkanGuiTargetPoolStatus::ACQUIRED, &slot.identity,
                        static_cast<uint64_t>(previous), static_cast<uint64_t>(slot.state),
                        slot.contentGeneration, consumers, 0, 304, 1, 1, 4, 2, false);
    return VulkanGuiTargetPoolStatus::ACQUIRED;
  }
  RecordGuiPoolReturn(305, VulkanGuiTargetPoolStatus::INVALID_LEASE, nullptr, 0, 0, 0,
                      m_slots.size(), 0, 305,
                      static_cast<uint64_t>(VulkanGuiTargetSlotState::GUI_OWNED),
                      static_cast<uint64_t>(m_slots.size()), 2, 0, false);
  return VulkanGuiTargetPoolStatus::INVALID_LEASE;
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::ReleaseUnconsumed(
    VulkanGuiCompletedTargetLease& lease) noexcept
{
  auto* slot = Find(lease.m_identity);
  auto* consumer = FindConsumer(lease);
  const auto stateBefore = slot ? slot->state : VulkanGuiTargetSlotState::CONTAINED;
  if (!slot || !consumer || consumer->completionRecorded || consumer->pending)
  {
    if (slot)
    {
      const auto ready = slot->contentValid && slot->target &&
                         slot->target->State() == VulkanOffscreenTargetState::READY;
      RecordConsumerLifecycle(*slot, lease.m_consumerLeaseIdentity, 0,
                              static_cast<uint8_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                       GUI_CONTENT_LEASE_RELEASE),
                              consumer != nullptr, consumer != nullptr,
                              consumer && consumer->pending, consumer && consumer->pending,
                              consumer && consumer->completionRecorded,
                              consumer && consumer->completionRecorded);
      RecordSlotLifecycle(*slot, slot->state, slot->state, slot->consumers.size(),
                          m_currentContentSlot.value_or(m_slots.size()), ready,
                          lease.m_consumerLeaseIdentity,
                          static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                    GUI_CONTENT_LEASE_RELEASE),
                          VulkanGuiTargetPoolStatus::INVALID_LEASE);
    }
    RecordGuiPoolReturn(400, VulkanGuiTargetPoolStatus::INVALID_LEASE,
                        slot ? &slot->identity : nullptr, static_cast<uint64_t>(stateBefore),
                        static_cast<uint64_t>(slot ? slot->state : stateBefore),
                        slot ? slot->contentGeneration : 0,
                        slot ? slot->consumers.size() : 0, lease.m_consumerLeaseIdentity,
                        !slot ? 400 : !consumer ? 401 : consumer->completionRecorded ? 402 :
                        consumer->pending ? 403 : 404,
                        0, 1, 1, 1, false);
    return VulkanGuiTargetPoolStatus::INVALID_LEASE;
  }
  const auto previous = slot->state;
  const auto consumers = slot->consumers.size();
  const auto current = m_currentContentSlot.value_or(m_slots.size());
  const bool ready = slot->contentValid && slot->target &&
                     slot->target->State() == VulkanOffscreenTargetState::READY;
  std::erase_if(slot->consumers, [&](const ConsumerUse& use)
                { return use.identity == lease.m_consumerLeaseIdentity; });
  UpdateConsumerState(*slot);
  RecordConsumerLifecycle(*slot, lease.m_consumerLeaseIdentity, 0,
                          static_cast<uint8_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                   GUI_CONTENT_LEASE_RELEASE),
                          true, false, false, false, false, false);
  lease.m_active = false;
  lease.m_pool = nullptr;
  RecordSlotLifecycle(*slot, previous, slot->state, consumers, current, ready,
                      lease.m_consumerLeaseIdentity,
                      static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                GUI_CONTENT_LEASE_RELEASE),
                      VulkanGuiTargetPoolStatus::ACQUIRED);
  RecordGuiPoolReturn(401, VulkanGuiTargetPoolStatus::ACQUIRED, &slot->identity,
                      static_cast<uint64_t>(previous), static_cast<uint64_t>(slot->state),
                      slot->contentGeneration, slot->consumers.size(),
                      lease.m_consumerLeaseIdentity, 0, 0, 1, 2, 2, false);
  return VulkanGuiTargetPoolStatus::ACQUIRED;
}

std::optional<VulkanGuiRetainedContentLeaseIdentity>
VulkanGuiTargetPool::ObserveRetainableCurrentContent(
    const VulkanGuiCompletedTargetLease& lease,
    VulkanGuiRetainedContentQualification* qualification) const noexcept
{
  if (qualification)
    *qualification = {};
  const auto* slot = Find(lease.m_identity);
  const auto* consumer = FindConsumer(lease);
  const auto ownedSlots = std::count_if(m_slots.begin(), m_slots.end(), [](const Slot& owned)
  {
    return owned.state != VulkanGuiTargetSlotState::FREE &&
           owned.state != VulkanGuiTargetSlotState::CONTAINED;
  });
  if (qualification)
  {
    qualification->outstandingSlotCount = ownedSlots;
    if (slot)
    {
      qualification->poolGeneration = slot->identity.poolGeneration;
      qualification->slot = slot->identity.slot;
      qualification->slotGeneration = slot->identity.slotGeneration;
      qualification->targetGeneration = slot->identity.targetGeneration;
      qualification->contentGeneration = slot->contentGeneration;
      qualification->imageGeneration = slot->target ? slot->target->ImageGeneration() : 0;
      qualification->consumerCount = slot->consumers.size();
      qualification->consumerLeaseIdentity = lease.m_consumerLeaseIdentity;
    }
  }

  // Keep this as one evaluation: each bit is the exact predicate used below to authorize
  // retention, and the returned identity is issued only if every predicate passes.
  uint64_t firstFailedPredicate = UINT64_MAX;
  const auto check = [qualification, &firstFailedPredicate](unsigned bit, bool pass)
  {
    if (!pass && firstFailedPredicate == UINT64_MAX)
      firstFailedPredicate = bit;
    if (qualification)
    {
      qualification->evaluatedMask |= uint64_t{1} << (bit + 2);
      if (pass)
        qualification->passedMask |= uint64_t{1} << (bit + 2);
    }
    return pass;
  };
  bool valid = true;
  valid &= check(0, slot != nullptr && consumer != nullptr);
  const bool currentSlot = slot && m_currentContentSlot &&
                           *m_currentContentSlot == lease.m_identity.slot;
  valid &= check(1, currentSlot);
  valid &= check(2, slot && slot->contentValid && slot->target);
  valid &= check(3, slot && slot->consumers.size() == 1);
  valid &= check(4, consumer && !consumer->completionRecorded && !consumer->pending);
  valid &= check(5, slot && slot->state == VulkanGuiTargetSlotState::CONSUMER_OWNED);
  valid &= check(6, slot && slot->target &&
                        slot->target->State() == VulkanOffscreenTargetState::READY);
  valid &= check(7, slot && slot->target && slot->target->Image());
  valid &= check(8, slot && slot->target &&
                        slot->target->ExecutionContext() == m_executionContext);
  valid &= check(9, slot && slot->target && slot->target->Image() &&
                        slot->target->Image()->Layout() ==
                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  valid &= check(10, slot && slot->target &&
                         VulkanGuiWorkingTargetContract::Matches(*slot->target));
  valid &= check(11, ownedSlots == 1);
  if (!valid)
  {
    RecordGuiPoolReturn(440, VulkanGuiTargetPoolStatus::INVALID_LEASE,
                        slot ? &slot->identity : nullptr,
                        static_cast<uint64_t>(slot ? slot->state : VulkanGuiTargetSlotState::CONTAINED),
                        static_cast<uint64_t>(slot ? slot->state : VulkanGuiTargetSlotState::CONTAINED),
                        slot ? slot->contentGeneration : 0,
                        slot ? slot->consumers.size() : 0, lease.m_consumerLeaseIdentity,
                        firstFailedPredicate == UINT64_MAX ? 451 : 440 + firstFailedPredicate,
                        1, 0, 1, 1, false);
    return std::nullopt;
  }

  VulkanGuiRetainedContentLeaseIdentity identity{
      {slot->identity, slot->contentGeneration, slot->target->ImageGeneration()},
      lease.m_consumerLeaseIdentity};
  return identity.IsValid() ? std::optional{identity} : std::nullopt;
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::ReleaseRetainedCurrentContent(
    VulkanGuiCompletedTargetLease& lease,
    const VulkanGuiRetainedContentLeaseIdentity& identity) noexcept
{
  const auto observed = ObserveRetainableCurrentContent(lease);
  if (!identity.IsValid() || !observed || *observed != identity)
  {
    const auto* slot = Find(lease.m_identity);
    RecordGuiPoolReturn(430, VulkanGuiTargetPoolStatus::INVALID_LEASE,
                        slot ? &slot->identity : nullptr,
                        static_cast<uint64_t>(slot ? slot->state : VulkanGuiTargetSlotState::CONTAINED),
                        static_cast<uint64_t>(slot ? slot->state : VulkanGuiTargetSlotState::CONTAINED),
                        slot ? slot->contentGeneration : 0,
                        slot ? slot->consumers.size() : 0, lease.m_consumerLeaseIdentity,
                        !identity.IsValid() ? 430 : !observed ? 431 : 432,
                        1, 0, 1, 1, false);
    return VulkanGuiTargetPoolStatus::INVALID_LEASE;
  }
  const auto* slot = Find(lease.m_identity);
  RecordGuiPoolReturn(431, VulkanGuiTargetPoolStatus::ACQUIRED,
                      slot ? &slot->identity : nullptr,
                      static_cast<uint64_t>(slot ? slot->state : VulkanGuiTargetSlotState::CONTAINED),
                      static_cast<uint64_t>(slot ? slot->state : VulkanGuiTargetSlotState::CONTAINED),
                      slot ? slot->contentGeneration : 0,
                      slot ? slot->consumers.size() : 0, lease.m_consumerLeaseIdentity,
                      0, 1, 1, 2, 2, false);
  return ReleaseUnconsumed(lease);
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::RecordConsumerUse(
    VulkanGuiCompletedTargetLease& lease, const VulkanCompletionToken& token) noexcept
{
  auto* slot = Find(lease.m_identity);
  auto* consumer = FindConsumer(lease);
  if (!slot || !consumer || consumer->pending ||
      !token.IsValid() || token.executionContext != m_executionContext ||
      token.executionContext != m_completion->ExecutionContext() ||
      token.queue != m_completion->QueueCoordinate() ||
      token.semaphore != m_completion->Semaphore())
  {
    if (slot)
    {
      const auto ready = slot->contentValid && slot->target &&
                         slot->target->State() == VulkanOffscreenTargetState::READY;
      RecordConsumerLifecycle(*slot, lease.m_consumerLeaseIdentity,
                              token.IsValid() ? token.timelineValue : 0,
                              static_cast<uint8_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                       GUI_READ_RECORD),
                              consumer != nullptr, consumer != nullptr,
                              consumer && consumer->pending, consumer && consumer->pending,
                              consumer && consumer->completionRecorded,
                              consumer && consumer->completionRecorded);
      RecordSlotLifecycle(*slot, slot->state, slot->state, slot->consumers.size(),
                          m_currentContentSlot.value_or(m_slots.size()), ready,
                          lease.m_consumerLeaseIdentity,
                          static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                    GUI_READ_RECORD),
                          VulkanGuiTargetPoolStatus::INVALID_LEASE);
    }
    const uint64_t predicate = !slot ? 410 : !consumer ? 411 : consumer->pending ? 412 :
        !token.IsValid() ? 413 : token.executionContext != m_executionContext ? 414 :
        token.executionContext != m_completion->ExecutionContext() ? 415 :
        token.queue != m_completion->QueueCoordinate() ? 416 : 417;
    RecordGuiPoolReturn(410, VulkanGuiTargetPoolStatus::INVALID_LEASE,
                        slot ? &slot->identity : nullptr,
                        static_cast<uint64_t>(slot ? slot->state : VulkanGuiTargetSlotState::CONTAINED),
                        static_cast<uint64_t>(slot ? slot->state : VulkanGuiTargetSlotState::CONTAINED),
                        slot ? slot->contentGeneration : 0,
                        slot ? slot->consumers.size() : 0, lease.m_consumerLeaseIdentity,
                        predicate, 1, 0, 1, 1, false);
    return VulkanGuiTargetPoolStatus::INVALID_LEASE;
  }
  if (consumer->completionRecorded &&
      token.timelineValue <= consumer->completion.timelineValue)
  {
    RecordConsumerLifecycle(*slot, lease.m_consumerLeaseIdentity, token.timelineValue,
                            static_cast<uint8_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                     GUI_READ_RECORD),
                            true, true, consumer->pending, consumer->pending, true, true);
    RecordSlotLifecycle(*slot, slot->state, slot->state, slot->consumers.size(),
                        m_currentContentSlot.value_or(m_slots.size()),
                        slot->contentValid && slot->target &&
                            slot->target->State() == VulkanOffscreenTargetState::READY,
                        lease.m_consumerLeaseIdentity,
                        static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                  GUI_READ_RECORD),
                        VulkanGuiTargetPoolStatus::INVALID_LEASE);
    RecordGuiPoolReturn(411, VulkanGuiTargetPoolStatus::INVALID_LEASE, &slot->identity,
                        static_cast<uint64_t>(slot->state), static_cast<uint64_t>(slot->state),
                        slot->contentGeneration, slot->consumers.size(),
                        lease.m_consumerLeaseIdentity, 418, consumer->completion.timelineValue,
                        token.timelineValue, 1, 1, false);
    return VulkanGuiTargetPoolStatus::INVALID_LEASE;
  }
  const auto previous = slot->state;
  const auto consumers = slot->consumers.size();
  const auto current = m_currentContentSlot.value_or(m_slots.size());
  const bool ready = slot->contentValid && slot->target &&
                     slot->target->State() == VulkanOffscreenTargetState::READY;
  consumer->completion = token;
  consumer->completionRecorded = true;
  RecordConsumerLifecycle(*slot, consumer->identity, token.timelineValue,
                          static_cast<uint8_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                   GUI_READ_RECORD),
                          true, true, consumer->pending, consumer->pending, false, true);
  RecordSlotLifecycle(*slot, previous, previous, consumers, current, ready,
                      lease.m_consumerLeaseIdentity,
                      static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                GUI_READ_RECORD),
                      VulkanGuiTargetPoolStatus::ACQUIRED);
  RecordGuiPoolReturn(412, VulkanGuiTargetPoolStatus::ACQUIRED, &slot->identity,
                      static_cast<uint64_t>(previous), static_cast<uint64_t>(previous),
                      slot->contentGeneration, slot->consumers.size(),
                      lease.m_consumerLeaseIdentity, 0, 1, 1, 2, 2, false);
  return VulkanGuiTargetPoolStatus::ACQUIRED;
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::FinishConsumerUse(
    VulkanGuiCompletedTargetLease& lease) noexcept
{
  auto* slot = Find(lease.m_identity);
  auto* consumer = FindConsumer(lease);
  if (!slot || !consumer || !consumer->completionRecorded || !consumer->completion.IsValid())
  {
    if (slot)
      RecordSlotLifecycle(*slot, slot->state, slot->state, slot->consumers.size(),
                          m_currentContentSlot.value_or(m_slots.size()),
                          slot->contentValid && slot->target &&
                              slot->target->State() == VulkanOffscreenTargetState::READY,
                          lease.m_consumerLeaseIdentity,
                          static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                    GUI_READ_PENDING),
                          VulkanGuiTargetPoolStatus::INVALID_LEASE);
    const uint64_t predicate = !slot ? 420 : !consumer ? 421 :
        !consumer->completionRecorded ? 422 : 423;
    RecordGuiPoolReturn(420, VulkanGuiTargetPoolStatus::INVALID_LEASE,
                        slot ? &slot->identity : nullptr,
                        static_cast<uint64_t>(slot ? slot->state : VulkanGuiTargetSlotState::CONTAINED),
                        static_cast<uint64_t>(slot ? slot->state : VulkanGuiTargetSlotState::CONTAINED),
                        slot ? slot->contentGeneration : 0,
                        slot ? slot->consumers.size() : 0, lease.m_consumerLeaseIdentity,
                        predicate, 1, 0, 1, 1, false);
    return VulkanGuiTargetPoolStatus::INVALID_LEASE;
  }
  consumer->pending = true;
  const auto before = slot->state;
  const auto consumers = slot->consumers.size();
  const auto current = m_currentContentSlot.value_or(m_slots.size());
  const bool ready = slot->contentValid && slot->target &&
                     slot->target->State() == VulkanOffscreenTargetState::READY;
  RecordConsumerLifecycle(*slot, consumer->identity, consumer->completion.timelineValue,
                          static_cast<uint8_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                   GUI_READ_PENDING),
                          true, true, false, true, consumer->completionRecorded,
                          consumer->completionRecorded);
  UpdateConsumerState(*slot);
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-GUI-COMPOSITION-INPUT phase=RELEASE targetGeneration={} imageGeneration={} "
      "slot={} slotGeneration={} consumerLease={} completionToken={} stateBefore={} stateAfter={} "
      "completionObserved=false",
      slot->identity.targetGeneration, slot->target->ImageGeneration(), slot->identity.slot,
      slot->identity.slotGeneration, consumer->identity, consumer->completion.timelineValue,
      static_cast<int>(before), static_cast<int>(slot->state));
  lease.m_active = false;
  lease.m_pool = nullptr;
  RecordSlotLifecycle(*slot, before, slot->state, consumers, current, ready,
                      consumer->identity,
                      static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                GUI_READ_PENDING),
                      VulkanGuiTargetPoolStatus::ACQUIRED);
  RecordGuiPoolReturn(421, VulkanGuiTargetPoolStatus::ACQUIRED, &slot->identity,
                      static_cast<uint64_t>(before), static_cast<uint64_t>(slot->state),
                      slot->contentGeneration, slot->consumers.size(),
                      lease.m_consumerLeaseIdentity, 0, 1, 1, 2, 2, false);
  return VulkanGuiTargetPoolStatus::ACQUIRED;
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::MarkConsumerPending(
    VulkanGuiCompletedTargetLease& lease, const VulkanCompletionToken& token) noexcept
{
  const auto recorded = RecordConsumerUse(lease, token);
  return recorded == VulkanGuiTargetPoolStatus::ACQUIRED ? FinishConsumerUse(lease) : recorded;
}

bool VulkanGuiTargetPool::HasPendingConsumerUse(
    const VulkanGuiCompletedTargetLease& lease,
    const VulkanCompletionToken& token) const noexcept
{
  // FinishConsumerUse relinquishes the readable lease but retains its immutable
  // slot and consumer identities. Do not use FindConsumer, which requires readability.
  if (lease.m_active || lease.m_pool || !lease.m_consumerLeaseIdentity ||
      !token.IsValid() || token.executionContext != m_executionContext ||
      !m_completion || token.executionContext != m_completion->ExecutionContext() ||
      token.queue != m_completion->QueueCoordinate() ||
      token.semaphore != m_completion->Semaphore())
    return false;
  const auto* slot = Find(lease.m_identity);
  if (!slot || !slot->contentValid || !slot->target ||
      slot->contentGeneration != lease.m_contentGeneration ||
      (slot->state != VulkanGuiTargetSlotState::CONSUMER_PENDING &&
       slot->state != VulkanGuiTargetSlotState::CONSUMER_OWNED))
    return false;
  const auto consumer = std::find_if(
      slot->consumers.begin(), slot->consumers.end(),
      [&](const ConsumerUse& use) { return use.identity == lease.m_consumerLeaseIdentity; });
  return consumer != slot->consumers.end() && consumer->pending &&
         consumer->completionRecorded && consumer->completion == token;
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::ContainConsumerAfterIssue(
    VulkanGuiCompletedTargetLease& lease,
    const VulkanGpuCompletionDependency& completion) noexcept
{
  auto* slot = Find(lease.m_identity);
  if (!slot || !FindConsumer(lease))
    return VulkanGuiTargetPoolStatus::INVALID_LEASE;
  Contain(*slot, &completion);
  lease.m_active = false;
  lease.m_pool = nullptr;
  return VulkanGuiTargetPoolStatus::CONTAINED;
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::ContainConsumerAfterIssue(
    VulkanGuiCompletedTargetLease& lease) noexcept
{
  auto* slot = Find(lease.m_identity);
  if (!slot || !FindConsumer(lease))
    return VulkanGuiTargetPoolStatus::INVALID_LEASE;
  Contain(*slot, nullptr, true);
  lease.m_active = false;
  lease.m_pool = nullptr;
  return VulkanGuiTargetPoolStatus::CONTAINED;
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::Poll() noexcept
{
  for (auto& slot : m_slots)
  {
    if (slot.consumers.empty())
      continue;
    for (auto it = slot.consumers.begin(); it != slot.consumers.end();)
    {
      if (!it->pending)
      {
        ++it;
        continue;
      }
      const auto status = m_completion->Poll(it->completion);
      if (status == VulkanCompletionPollStatus::COMPLETE)
      {
        const auto completedDependency = it->completion;
        if (slot.target && slot.target->m_guiImage &&
            slot.target->m_guiImage->m_backend &&
            slot.target->m_guiImage->m_backend->HasGuiImageCompletion(
                slot.target->m_guiImage, completedDependency) &&
            !slot.target->m_guiImage->m_backend->CompleteGuiImageAccess(
                slot.target->m_guiImage, completedDependency))
        {
          Contain(slot);
          break;
        }
        const auto previous = slot.state;
        const auto consumersBefore = slot.consumers.size();
        const auto current = m_currentContentSlot.value_or(m_slots.size());
        const bool ready = slot.contentValid && slot.target &&
                           slot.target->State() == VulkanOffscreenTargetState::READY;
        const auto completedToken = it->completion.timelineValue;
        const auto consumerIdentity = it->identity;
        RecordConsumerLifecycle(slot, consumerIdentity, completedToken,
                                static_cast<uint8_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                         GUI_READ_COMPLETE),
                                true, false, true, false, true, false);
        it = slot.consumers.erase(it);
        UpdateConsumerState(slot);
        RecordSlotLifecycle(slot, previous, slot.state, consumersBefore, current, ready,
                            consumerIdentity,
                            static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                      GUI_READ_COMPLETE),
                            VulkanGuiTargetPoolStatus::ACQUIRED);
        KODI_VIDEO_DIAGNOSTIC_LOG(
            LOGINFO,
            "VULKAN-GUI-COMPOSITION-INPUT phase=RELEASE targetGeneration={} imageGeneration={} "
            "slot={} slotGeneration={} consumerLease={} completionToken={} state={} "
            "remainingReaders={} contentValid={} completionObserved=true",
            slot.identity.targetGeneration, slot.target ? slot.target->ImageGeneration() : 0,
            slot.identity.slot, slot.identity.slotGeneration, consumerIdentity, completedToken,
            static_cast<int>(slot.state), slot.consumers.size(), slot.contentValid);
      }
      else if (status == VulkanCompletionPollStatus::QUERY_FAILED ||
               status == VulkanCompletionPollStatus::DEVICE_LOST)
      {
        Contain(slot);
        break;
      }
      else
      {
        RecordConsumerLifecycle(slot, it->identity, it->completion.timelineValue,
                                static_cast<uint8_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                         GUI_READ_RECONCILE_PENDING),
                                true, true, true, true, true, true);
        ++it;
      }
    }
  }
  return VulkanGuiTargetPoolStatus::ACQUIRED;
}

bool VulkanGuiTargetPool::HasOutstandingOwnership() const noexcept
{
  for (const auto& slot : m_slots)
  {
    if (slot.state != VulkanGuiTargetSlotState::FREE &&
        slot.state != VulkanGuiTargetSlotState::CONTAINED)
      return true;
  }
  return false;
}

bool VulkanGuiTargetPool::HasPendingConsumerUse(
    const VulkanGuiTargetSlotIdentity& target,
    uint64_t consumerLeaseIdentity,
    const VulkanCompletionToken& completion) const noexcept
{
  if (!target.IsValid() || consumerLeaseIdentity == 0 || !completion.IsValid())
    return false;
  const auto* const slot = Find(target);
  if (!slot)
    return false;
  const auto use = std::find_if(slot->consumers.begin(), slot->consumers.end(),
                                [&](const ConsumerUse& candidate) {
                                  return candidate.identity == consumerLeaseIdentity &&
                                         candidate.pending &&
                                         candidate.completion == completion;
                                });
  return use != slot->consumers.end();
}

void VulkanGuiTargetPool::RecordSlotLifecycle(
    const Slot& slot,
    VulkanGuiTargetSlotState previous,
    VulkanGuiTargetSlotState requested,
    std::size_t consumersBefore,
    std::size_t currentBefore,
    bool readyBefore,
    uint64_t leaseIdentity,
    uint16_t operation,
    VulkanGuiTargetPoolStatus result) const noexcept
{
  if (!KODI::UTILS::FlightRecorderIsEnabled())
    return;
  const std::size_t slotIndex = static_cast<std::size_t>(&slot - m_slots.data());
  const std::size_t currentAfter = m_currentContentSlot.value_or(m_slots.size());
  const bool readyAfter = slot.contentValid && slot.target &&
                          slot.target->State() == VulkanOffscreenTargetState::READY;
  const auto statePack = static_cast<uint64_t>(previous) |
                         (static_cast<uint64_t>(requested) << 8) |
                         (static_cast<uint64_t>(slot.state) << 16);
  const auto consumerPack = (static_cast<uint64_t>(consumersBefore) << 32) |
                            static_cast<uint64_t>(slot.consumers.size());
  const auto currentPack = (static_cast<uint64_t>(currentBefore) << 32) | currentAfter;
  const auto readinessPack = static_cast<uint64_t>(readyBefore) |
                             (static_cast<uint64_t>(readyAfter) << 1) |
                             (static_cast<uint64_t>(slot.contentValid) << 2);
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::RUNTIME, KODI::UTILS::FlightEvent::STATE,
      static_cast<uint16_t>(operation | (static_cast<uint16_t>(result) << 8)),
      static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipReason::SLOT_LIFECYCLE),
      {m_commandOrigin.ownerIdentity, m_commandOrigin.runtimeGeneration, m_poolGeneration,
       slotIndex, slot.identity.slotGeneration, slot.identity.targetGeneration, leaseIdentity,
       slot.contentGeneration, statePack, consumerPack, currentPack, readinessPack});
}

void VulkanGuiTargetPool::RecordOwnershipFlightEvents(
    uint64_t runtimeOwner,
    uint64_t runtimeGeneration,
    uint64_t presentationTargetGeneration) const noexcept
{
  if (!KODI::UTILS::FlightRecorderIsEnabled())
    return;

  std::size_t outstanding = 0;
  for (const auto& slot : m_slots)
    outstanding += slot.state != VulkanGuiTargetSlotState::FREE &&
                   slot.state != VulkanGuiTargetSlotState::CONTAINED;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::RUNTIME, KODI::UTILS::FlightEvent::STATE,
      static_cast<uint16_t>(outstanding != 0), 250,
      {runtimeOwner, runtimeGeneration, presentationTargetGeneration, m_poolGeneration,
       outstanding, m_slots.size(), m_currentContentSlot.value_or(m_slots.size()),
       m_executionContext.contextGeneration, HasCurrentContent(), HasDefinedContent(), 0, 0});

  for (const auto& slot : m_slots)
  {
    if (slot.state == VulkanGuiTargetSlotState::FREE ||
        slot.state == VulkanGuiTargetSlotState::CONTAINED)
      continue;
    const bool current = m_currentContentSlot &&
                         *m_currentContentSlot == static_cast<std::size_t>(&slot - m_slots.data());
    const bool targetReady = slot.target && slot.target->State() == VulkanOffscreenTargetState::READY;
    const auto layout = slot.target && slot.target->Image()
                            ? static_cast<uint64_t>(slot.target->Image()->Layout())
                            : uint64_t{0};
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::RUNTIME, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(slot.state), 251,
        {runtimeOwner, runtimeGeneration, presentationTargetGeneration, slot.identity.poolGeneration,
         slot.identity.slot, slot.identity.slotGeneration, slot.identity.targetGeneration,
         slot.contentGeneration, slot.contentValid, current, slot.consumers.size(),
         slot.target ? slot.target->ImageGeneration() : 0});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::RUNTIME, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(targetReady), 256,
        {runtimeOwner, runtimeGeneration, presentationTargetGeneration,
         slot.identity.poolGeneration, slot.identity.slot, slot.identity.slotGeneration,
         slot.identity.targetGeneration, slot.target ? slot.target->ImageGeneration() : 0,
         slot.target ? static_cast<uint64_t>(slot.target->State()) : 0,
         slot.target && slot.target->Image() ? layout : 0,
         slot.target ? slot.target->ExecutionContext().contextGeneration : 0, current});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::RUNTIME, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(slot.state),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipReason::SLOT_DEPENDENCY),
        {runtimeOwner, runtimeGeneration, presentationTargetGeneration,
         slot.identity.poolGeneration, slot.identity.slot, slot.identity.slotGeneration,
         slot.identity.targetGeneration, slot.guiToken.IsValid(), slot.guiToken.timelineValue,
         slot.guiToken.executionContext.contextGeneration, slot.pixelProbeToken.IsValid(),
         slot.pixelProbeToken.timelineValue});
    for (const auto& consumer : slot.consumers)
    {
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::RUNTIME, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>((consumer.pending ? 1 : 0) |
                                (consumer.completionRecorded ? 2 : 0) |
                                (targetReady ? 4 : 0)), 252,
          {runtimeOwner, runtimeGeneration, presentationTargetGeneration,
           slot.identity.poolGeneration, slot.identity.slot, slot.identity.slotGeneration,
           consumer.identity, consumer.completion.timelineValue, consumer.pending,
           consumer.completionRecorded, current, layout});
    }
  }
}

void VulkanGuiTargetPool::RecordConsumerLifecycle(
    const Slot& slot,
    uint64_t leaseIdentity,
    uint64_t completionToken,
    uint8_t operation,
    bool presentBefore,
    bool presentAfter,
    bool pendingBefore,
    bool pendingAfter,
    bool recordedBefore,
    bool recordedAfter) const noexcept
{
  if (!KODI::UTILS::FlightRecorderIsEnabled())
    return;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::RUNTIME, KODI::UTILS::FlightEvent::STATE,
      operation, static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipReason::CONSUMER_LIFECYCLE),
      {m_commandOrigin.ownerIdentity, m_commandOrigin.runtimeGeneration,
       slot.identity.poolGeneration, slot.identity.slot, slot.identity.slotGeneration,
       slot.identity.targetGeneration, leaseIdentity, completionToken,
       static_cast<uint64_t>(presentBefore) | (static_cast<uint64_t>(presentAfter) << 1),
       static_cast<uint64_t>(pendingBefore) | (static_cast<uint64_t>(pendingAfter) << 1),
       static_cast<uint64_t>(recordedBefore) | (static_cast<uint64_t>(recordedAfter) << 1),
       m_executionContext.contextGeneration});
}

void VulkanGuiTargetPool::AppendOwnershipDiagnosticKey(std::vector<uint64_t>& key) const
{
  key.insert(key.end(), {m_poolGeneration, m_slots.size(),
                         m_currentContentSlot.value_or(m_slots.size())});
  for (const auto& slot : m_slots)
  {
    if (slot.state == VulkanGuiTargetSlotState::FREE ||
        slot.state == VulkanGuiTargetSlotState::CONTAINED)
      continue;
    key.insert(key.end(), {slot.identity.slot, slot.identity.slotGeneration,
                           slot.identity.targetGeneration, static_cast<uint64_t>(slot.state),
                           slot.contentGeneration, slot.contentValid, slot.consumers.size(),
                           slot.target ? slot.target->ImageGeneration() : 0,
                           slot.target ? static_cast<uint64_t>(slot.target->State()) : 0,
                           slot.target && slot.target->Image()
                               ? static_cast<uint64_t>(slot.target->Image()->Layout())
                               : 0});
    for (const auto& consumer : slot.consumers)
      key.insert(key.end(), {consumer.identity, consumer.pending, consumer.completionRecorded,
                             consumer.completion.timelineValue});
  }
}

VulkanGuiTargetPool::Slot* VulkanGuiTargetPool::Find(
    const VulkanGuiTargetSlotIdentity& identity) noexcept
{
  if (identity.slot >= m_slots.size())
    return nullptr;
  auto& slot = m_slots[identity.slot];
  return slot.identity == identity ? &slot : nullptr;
}

const VulkanGuiTargetPool::Slot* VulkanGuiTargetPool::Find(
    const VulkanGuiTargetSlotIdentity& identity) const noexcept
{
  if (identity.slot >= m_slots.size())
    return nullptr;
  const auto& slot = m_slots[identity.slot];
  return slot.identity == identity ? &slot : nullptr;
}

const VulkanGuiTargetPool::ConsumerUse* VulkanGuiTargetPool::FindConsumer(
    const VulkanGuiCompletedTargetLease& lease) const noexcept
{
  if (!lease.m_active || lease.m_pool != this)
    return nullptr;
  const auto* slot = lease.m_identity.slot < m_slots.size()
                         ? &m_slots[lease.m_identity.slot]
                         : nullptr;
  if (!slot || slot->identity != lease.m_identity)
    return nullptr;
  const auto it = std::find_if(slot->consumers.begin(), slot->consumers.end(),
                               [&](const ConsumerUse& use)
                               { return use.identity == lease.m_consumerLeaseIdentity; });
  return it == slot->consumers.end() ? nullptr : &*it;
}

VulkanGuiTargetPool::ConsumerUse* VulkanGuiTargetPool::FindConsumer(
    const VulkanGuiCompletedTargetLease& lease) noexcept
{
  return const_cast<ConsumerUse*>(std::as_const(*this).FindConsumer(lease));
}

void VulkanGuiTargetPool::UpdateConsumerState(Slot& slot) noexcept
{
  if (slot.state == VulkanGuiTargetSlotState::CONTAINED ||
      slot.state == VulkanGuiTargetSlotState::GUI_OWNED ||
      slot.state == VulkanGuiTargetSlotState::GUI_PENDING ||
      slot.state == VulkanGuiTargetSlotState::RETIRING)
    return;
  if (slot.consumers.empty())
    slot.state = VulkanGuiTargetSlotState::FREE;
  else if (std::any_of(slot.consumers.begin(), slot.consumers.end(),
                       [](const ConsumerUse& use) { return !use.pending; }))
    slot.state = VulkanGuiTargetSlotState::CONSUMER_OWNED;
  else
    slot.state = VulkanGuiTargetSlotState::CONSUMER_PENDING;
}

void VulkanGuiTargetPool::Contain(Slot& slot,
                                  const VulkanGpuCompletionDependency* issued,
                                  bool issueMayHaveOccurred) noexcept
{
  const auto previous = slot.state;
  const auto consumersBefore = slot.consumers.size();
  const auto currentBefore = m_currentContentSlot.value_or(m_slots.size());
  const bool readyBefore = slot.contentValid && slot.target &&
                           slot.target->State() == VulkanOffscreenTargetState::READY;
  if (m_currentContentSlot && *m_currentContentSlot < m_slots.size() &&
      &m_slots[*m_currentContentSlot] == &slot)
    m_currentContentSlot.reset();
  const bool noSubmission = !issued && !issueMayHaveOccurred &&
      (slot.state == VulkanGuiTargetSlotState::FREE ||
       slot.state == VulkanGuiTargetSlotState::GUI_OWNED ||
       std::none_of(slot.consumers.begin(), slot.consumers.end(),
                    [](const ConsumerUse& use) { return use.completionRecorded; }));
  auto target = std::move(slot.target);
  VulkanCompletionToken token = slot.guiToken;
  for (const auto& consumer : slot.consumers)
  {
    if (consumer.completionRecorded && consumer.completion.IsValid() &&
        (!token.IsValid() || consumer.completion.timelineValue > token.timelineValue))
      token = consumer.completion;
  }
  // An older GUI or reader marker cannot certify a newly issued unmarked read.
  // Only an accepted dependency in this exact queue domain can bound that read.
  if (issued)
  {
    const auto& witness = issued->Token();
    if (!issued->IsValid() || !m_completion ||
        witness.executionContext != m_executionContext ||
        witness.executionContext != m_completion->ExecutionContext() ||
        witness.queue != m_completion->QueueCoordinate() ||
        witness.semaphore != m_completion->Semaphore())
      token = {};
    else if (!token.IsValid() || witness.timelineValue > token.timelineValue)
      token = witness;
  }
  else if (issueMayHaveOccurred)
  {
    // Existing GUI or reader markers predate this unproven access and cannot
    // authorize destruction of the image after a possible new libplacebo read.
    token = {};
  }
  auto pixelProbe = std::move(slot.pixelProbe);
  for (const auto& consumer : slot.consumers)
  {
    RecordConsumerLifecycle(slot, consumer.identity,
                            consumer.completionRecorded ? consumer.completion.timelineValue : 0,
                            static_cast<uint8_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                     GUI_SLOT_CONTAIN),
                            true, false, consumer.pending, consumer.pending,
                            consumer.completionRecorded, consumer.completionRecorded);
  }
  slot.pixelProbeToken = {};
  if (pixelProbe)
  {
    const bool retained =
        token.IsValid() && m_retirement
            ? m_retirement->Retire(token, std::move(pixelProbe))
            : m_retirement && m_retirement->RetainWithoutCompletion(std::move(pixelProbe));
    if (!retained && pixelProbe)
      pixelProbe->AbandonForDeviceTeardown();
  }
  if (target && noSubmission)
  {
    target.reset();
  }
  else if (target)
  {
    auto retirement = MakeVulkanOffscreenTargetRetirement(std::move(target));
    bool retained = false;
    if (retirement && m_retirement)
    {
      if (token.IsValid())
        retained = m_retirement->Retire(token, std::move(retirement));
      else
        retained = m_retirement->RetainWithoutCompletion(std::move(retirement));
    }
    if (!retained && retirement)
      retirement->AbandonForDeviceTeardown();
  }
  slot.state = VulkanGuiTargetSlotState::CONTAINED;
  slot.guiToken = {};
  slot.consumers.clear();
  RecordSlotLifecycle(slot, previous, VulkanGuiTargetSlotState::CONTAINED, consumersBefore,
                      currentBefore, readyBefore, 0,
                      static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                GUI_SLOT_CONTAIN),
                      VulkanGuiTargetPoolStatus::CONTAINED);
}

void VulkanGuiTargetPool::AbandonLease(VulkanGuiCompletedTargetLease& lease) noexcept
{
  if (auto* slot = Find(lease.m_identity))
  {
    const auto previous = slot->state;
    const auto consumers = slot->consumers.size();
    const auto current = m_currentContentSlot.value_or(m_slots.size());
    const bool ready = slot->contentValid && slot->target &&
                       slot->target->State() == VulkanOffscreenTargetState::READY;
    Contain(*slot);
    RecordSlotLifecycle(*slot, previous, VulkanGuiTargetSlotState::CONTAINED, consumers, current,
                        ready, lease.m_consumerLeaseIdentity,
                        static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipOperation::
                                                  GUI_SLOT_CONTAIN),
                        VulkanGuiTargetPoolStatus::CONTAINED);
  }
  lease.m_active = false;
  lease.m_pool = nullptr;
}

VulkanGuiTargetSlotState VulkanGuiTargetPool::State(std::size_t slot) const noexcept
{
  return slot < m_slots.size() ? m_slots[slot].state : VulkanGuiTargetSlotState::CONTAINED;
}
} // namespace KODI::RENDERING::VULKAN

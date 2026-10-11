#include "VulkanGuiTargetPool.h"
#include "utils/VulkanDiagnosticControl.h"

#include "VulkanGuiWorkingTargetContract.h"
#include "utils/log.h"

#include <limits>
#include <new>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
namespace
{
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
                                                             VkImageLayout layout) noexcept
  : m_pool(pool),
    m_identity(identity),
    m_extent(extent),
    m_format(format),
    m_layout(layout),
    m_active(true)
{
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
    slot.identity = {m_poolGeneration, m_slots.size(), 0, m_executionContext,
                     target->ImageGeneration()};
    slot.target = std::move(target);
    slot.consumerToken = {};
    slot.consumerUseRecorded = false;
    m_slots.emplace_back(std::move(slot));
  }
}

VulkanGuiTargetPool::~VulkanGuiTargetPool()
{
  for (auto& slot : m_slots)
  {
    if (slot.state != VulkanGuiTargetSlotState::FREE &&
        slot.state != VulkanGuiTargetSlotState::CONTAINED)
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
    ++slot.generation;
    slot.identity.slotGeneration = slot.generation;
    const uint64_t imageGeneration = slot.target->ImageGeneration();
    const bool loadExisting = isCurrent && slot.contentValid;
    std::unique_ptr<VulkanOffscreenTarget> target = std::move(slot.target);
    if (!executor.InstallTarget(target, loadExisting, slot.generation))
    {
      slot.target = std::move(target);
      return VulkanGuiTargetPoolStatus::INVALID_POOL;
    }
    slot.state = VulkanGuiTargetSlotState::GUI_OWNED;
    if (!loadExisting)
      m_fullReconstructionRequest = true;
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-GUI-TARGET phase=PRODUCER_ACQUIRE slot={} slotGeneration={} "
              "targetGeneration={} imageGeneration={} stateBefore={} stateAfter={} "
              "contentValidBefore={} chosenAsCurrentReadable={} fullReconstruction={} "
              "poolGeneration={} extent={}x{} result=ACQUIRED",
              slot.identity.slot, slot.identity.slotGeneration, slot.identity.targetGeneration,
              imageGeneration, static_cast<int>(VulkanGuiTargetSlotState::FREE),
              static_cast<int>(slot.state), slot.contentValid, isCurrent, !loadExisting,
              slot.identity.poolGeneration, m_extent.width, m_extent.height);
    return VulkanGuiTargetPoolStatus::ACQUIRED;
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
    if (slot->state != VulkanGuiTargetSlotState::FREE)
      reason = "slot_not_free";
    else if (!slot->contentValid || !slot->target)
      reason = !slot->contentValid ? "content_not_valid" : "target_absent";
    else if (slot->target->State() != VulkanOffscreenTargetState::READY ||
             slot->target->ExecutionContext() != m_executionContext || !slot->target->Image() ||
             slot->target->Image()->Layout() != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
             !VulkanGuiWorkingTargetContract::Matches(*slot->target))
      reason = "target_contract_invalid";
    else if (slot->generation == std::numeric_limits<uint64_t>::max())
      reason = "slot_generation_exhausted";
    else
    {
      ++slot->generation;
      slot->identity.slotGeneration = slot->generation;
      slot->consumerToken = {};
      slot->consumerUseRecorded = false;
      slot->state = VulkanGuiTargetSlotState::CONSUMER_OWNED;
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-GUI-COMPOSITION-INPUT phase=ACQUIRE source=CURRENT_CONTENT "
          "poolGeneration={} slot={} slotGeneration={} targetGeneration={} imageGeneration={} "
          "state={} contentValid=true result=ACQUIRED",
          slot->identity.poolGeneration, slot->identity.slot, slot->identity.slotGeneration,
          slot->identity.targetGeneration, slot->target->ImageGeneration(),
          static_cast<int>(slot->state));
      return VulkanGuiCompletedTargetLease(this, slot->identity, m_extent,
                                           slot->target->Image()->Format(),
                                           slot->target->Image()->Layout());
    }
  }

  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-GUI-COMPOSITION-INPUT phase=ACQUIRE source=CURRENT_CONTENT "
            "reason={} slot={} slotGeneration={} targetGeneration={} state={} contentValid={} "
            "result=UNAVAILABLE",
            reason, slot ? slot->identity.slot : 0, slot ? slot->identity.slotGeneration : 0,
            slot ? slot->identity.targetGeneration : 0, slot ? static_cast<int>(slot->state) : -1,
            slot ? slot->contentValid : false);
  return std::nullopt;
}

bool VulkanGuiTargetPool::HasCurrentContent() const noexcept
{
  if (!m_currentContentSlot || *m_currentContentSlot >= m_slots.size())
    return false;
  const auto& slot = m_slots[*m_currentContentSlot];
  return slot.state == VulkanGuiTargetSlotState::FREE && slot.contentValid && slot.target &&
         slot.target->State() == VulkanOffscreenTargetState::READY &&
         slot.target->ExecutionContext() == m_executionContext && slot.target->Image() &&
         slot.target->Image()->Layout() == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
         VulkanGuiWorkingTargetContract::Matches(*slot.target);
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

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::CompleteGuiFrame(
    VulkanGuiFrameExecutor& executor,
    const VulkanGuiFrameTransaction& transaction,
    bool materializationComplete,
    std::optional<VulkanGuiCompletedTargetLease>& lease,
    const VulkanGuiPixelProbeSelection* pixelProbeSelection) noexcept
{
  if (lease)
  {
    // A caller can move the lease out of its optional while leaving the optional
    // engaged. Such a moved-from lease no longer owns a slot and is safe to
    // clear; only an active lease needs the pool's exact unconsumed-release path.
    if (lease->IsValid() && ReleaseUnconsumed(*lease) != VulkanGuiTargetPoolStatus::ACQUIRED)
      return VulkanGuiTargetPoolStatus::INVALID_LEASE;
    lease.reset();
  }
  for (std::size_t i = 0; i < m_slots.size(); ++i)
  {
    auto& slot = m_slots[i];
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
        return VulkanGuiTargetPoolStatus::CONTAINED;
      }
      const auto result =
          slot.pixelProbe->Poll(*slot.target, *slot.target->m_commandPool, m_executionContext);
      if (result.status == VulkanGuiPixelProbeStatus::PENDING)
        return VulkanGuiTargetPoolStatus::PIXEL_PROBE_PENDING;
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
        return VulkanGuiTargetPoolStatus::PIXEL_PROBE_PENDING;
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
        return VulkanGuiTargetPoolStatus::CONTAINED;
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
        return VulkanGuiTargetPoolStatus::CONTAINED;
      }
      slot.target = std::move(completed->target);
      slot.guiToken = {};
    }
    if (!materializationComplete)
    {
      slot.contentValid = false;
      if (m_currentContentSlot && *m_currentContentSlot == i)
        m_currentContentSlot.reset();
      slot.consumerToken = {};
      slot.consumerUseRecorded = false;
      slot.state = VulkanGuiTargetSlotState::FREE;
      return VulkanGuiTargetPoolStatus::CONTENT_INCOMPLETE;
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
          return VulkanGuiTargetPoolStatus::PIXEL_PROBE_PENDING;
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
          return VulkanGuiTargetPoolStatus::PIXEL_PROBE_PENDING;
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
          return VulkanGuiTargetPoolStatus::CONTAINED;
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
    slot.contentValid = true;
    const auto previousCurrent = m_currentContentSlot;
    m_currentContentSlot = i;
    slot.state = VulkanGuiTargetSlotState::GUI_COMPLETE;
    lease =
        VulkanGuiCompletedTargetLease(this, slot.identity, m_extent, slot.target->Image()->Format(),
                                      slot.target->Image()->Layout());
    slot.state = VulkanGuiTargetSlotState::CONSUMER_OWNED;
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-GUI-TARGET phase=PUBLISH_COMPLETE slot={} slotGeneration={} "
              "targetGeneration={} imageGeneration={} previousReadableSlot={} newReadableSlot={} "
              "poolGeneration={} extent={}x{} contentValid=true",
              slot.identity.slot, slot.identity.slotGeneration, slot.identity.targetGeneration,
              slot.target->ImageGeneration(), previousCurrent ? *previousCurrent : m_slots.size(),
              i, slot.identity.poolGeneration, m_extent.width, m_extent.height);
    m_fullReconstructionRequest = false;
    return VulkanGuiTargetPoolStatus::ACQUIRED;
  }
  return VulkanGuiTargetPoolStatus::INVALID_LEASE;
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
      slot.state = VulkanGuiTargetSlotState::GUI_PENDING;
      slot.guiToken = transaction.completionToken;
      return VulkanGuiTargetPoolStatus::ACQUIRED;
    }
  }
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
      Contain(slot);
      return VulkanGuiTargetPoolStatus::CONTAINED;
    }
    auto target = executor.TakeReadyTarget();
    if (!target)
    {
      Contain(slot);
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
    return VulkanGuiTargetPoolStatus::ACQUIRED;
  }
  return VulkanGuiTargetPoolStatus::INVALID_LEASE;
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::ReleaseUnconsumed(
    VulkanGuiCompletedTargetLease& lease) noexcept
{
  auto* slot = Find(lease.m_identity);
  if (!slot || !lease.m_active || slot->state != VulkanGuiTargetSlotState::CONSUMER_OWNED ||
      slot->consumerUseRecorded)
    return VulkanGuiTargetPoolStatus::INVALID_LEASE;
  slot->state = VulkanGuiTargetSlotState::FREE;
  slot->consumerToken = {};
  slot->consumerUseRecorded = false;
  lease.m_active = false;
  lease.m_pool = nullptr;
  return VulkanGuiTargetPoolStatus::ACQUIRED;
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::RecordConsumerUse(
    VulkanGuiCompletedTargetLease& lease, const VulkanCompletionToken& token) noexcept
{
  auto* slot = Find(lease.m_identity);
  if (!slot || !lease.m_active || slot->state != VulkanGuiTargetSlotState::CONSUMER_OWNED ||
      !token.IsValid() || token.executionContext != m_executionContext ||
      token.executionContext != m_completion->ExecutionContext() ||
      token.queue != m_completion->QueueCoordinate() ||
      token.semaphore != m_completion->Semaphore())
    return VulkanGuiTargetPoolStatus::INVALID_LEASE;
  if (slot->consumerUseRecorded && token.timelineValue <= slot->consumerToken.timelineValue)
    return VulkanGuiTargetPoolStatus::INVALID_LEASE;
  slot->consumerToken = token;
  slot->consumerUseRecorded = true;
  return VulkanGuiTargetPoolStatus::ACQUIRED;
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::FinishConsumerUse(
    VulkanGuiCompletedTargetLease& lease) noexcept
{
  auto* slot = Find(lease.m_identity);
  if (!slot || !lease.m_active || slot->state != VulkanGuiTargetSlotState::CONSUMER_OWNED ||
      !slot->consumerUseRecorded || !slot->consumerToken.IsValid())
    return VulkanGuiTargetPoolStatus::INVALID_LEASE;
  slot->state = VulkanGuiTargetSlotState::CONSUMER_PENDING;
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-GUI-COMPOSITION-INPUT phase=RELEASE targetGeneration={} imageGeneration={} "
            "slot={} slotGeneration={} completionToken={} stateBefore={} stateAfter={} "
            "completionObserved=false",
            slot->identity.targetGeneration, slot->target->ImageGeneration(), slot->identity.slot,
            slot->identity.slotGeneration, slot->consumerToken.timelineValue,
            static_cast<int>(VulkanGuiTargetSlotState::CONSUMER_OWNED),
            static_cast<int>(slot->state));
  lease.m_active = false;
  lease.m_pool = nullptr;
  return VulkanGuiTargetPoolStatus::ACQUIRED;
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::MarkConsumerPending(
    VulkanGuiCompletedTargetLease& lease, const VulkanCompletionToken& token) noexcept
{
  const auto recorded = RecordConsumerUse(lease, token);
  return recorded == VulkanGuiTargetPoolStatus::ACQUIRED ? FinishConsumerUse(lease) : recorded;
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::Poll() noexcept
{
  for (auto& slot : m_slots)
  {
    if (slot.state != VulkanGuiTargetSlotState::CONSUMER_PENDING)
      continue;
    const auto status = m_completion->Poll(slot.consumerToken);
    if (status == VulkanCompletionPollStatus::COMPLETE)
    {
      const auto completedToken = slot.consumerToken.timelineValue;
      slot.consumerToken = {};
      slot.consumerUseRecorded = false;
      slot.state = VulkanGuiTargetSlotState::FREE;
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                "VULKAN-GUI-COMPOSITION-INPUT phase=RELEASE targetGeneration={} "
                "imageGeneration={} slot={} slotGeneration={} completionToken={} "
                "stateBefore={} stateAfter={} contentValid={} completionObserved=true",
                slot.identity.targetGeneration, slot.target ? slot.target->ImageGeneration() : 0,
                slot.identity.slot, slot.identity.slotGeneration, completedToken,
                static_cast<int>(VulkanGuiTargetSlotState::CONSUMER_PENDING),
                static_cast<int>(slot.state), slot.contentValid);
    }
    else if (status == VulkanCompletionPollStatus::QUERY_FAILED ||
             status == VulkanCompletionPollStatus::DEVICE_LOST)
      Contain(slot);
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

VulkanGuiTargetPool::Slot* VulkanGuiTargetPool::Find(
    const VulkanGuiTargetSlotIdentity& identity) noexcept
{
  if (identity.slot >= m_slots.size())
    return nullptr;
  auto& slot = m_slots[identity.slot];
  return slot.identity == identity ? &slot : nullptr;
}

void VulkanGuiTargetPool::Contain(Slot& slot) noexcept
{
  if (m_currentContentSlot && *m_currentContentSlot < m_slots.size() &&
      &m_slots[*m_currentContentSlot] == &slot)
    m_currentContentSlot.reset();
  const bool noSubmission =
      slot.state == VulkanGuiTargetSlotState::FREE ||
      slot.state == VulkanGuiTargetSlotState::GUI_OWNED ||
      (slot.state == VulkanGuiTargetSlotState::CONSUMER_OWNED && !slot.consumerUseRecorded);
  auto target = std::move(slot.target);
  const auto token = slot.consumerToken.IsValid() ? slot.consumerToken : slot.guiToken;
  auto pixelProbe = std::move(slot.pixelProbe);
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
  slot.consumerToken = {};
  slot.guiToken = {};
  slot.consumerUseRecorded = false;
}

void VulkanGuiTargetPool::AbandonLease(VulkanGuiCompletedTargetLease& lease) noexcept
{
  if (auto* slot = Find(lease.m_identity))
    Contain(*slot);
  lease.m_active = false;
  lease.m_pool = nullptr;
}

VulkanGuiTargetSlotState VulkanGuiTargetPool::State(std::size_t slot) const noexcept
{
  return slot < m_slots.size() ? m_slots[slot].state : VulkanGuiTargetSlotState::CONTAINED;
}
} // namespace KODI::RENDERING::VULKAN

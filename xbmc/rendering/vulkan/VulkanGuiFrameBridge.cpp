#include "VulkanGuiFrameBridge.h"

#include "utils/FlightRecorder.h"

#include <cstdint>
#include <limits>

namespace KODI::RENDERING::VULKAN
{
namespace
{
void RecordGuiBridgeReturnImpl(const VulkanGuiTargetPool* pool,
                           uint64_t site,
                           uint64_t result,
                           VulkanGuiFrameExecutorState before,
                           VulkanGuiFrameExecutorState after,
                           bool poolAvailable,
                           bool leaseValid,
                           bool pending,
                           uint64_t dependencyToken,
                           uint64_t targetGeneration,
                           uint64_t nextEdge,
                           bool asynchronous,
                           uint64_t nextEdgeAvailability = 0,
                           uint64_t missingAvailabilityFact = 0) noexcept
{
  if (!KODI::UTILS::FlightRecorderIsEnabled())
    return;
  // Each draw item traverses the bridge. Its successful RECORDED status is not a
  // transaction transition; event 345 carries non-success consumer outcomes.
  if (site == 3 && result == static_cast<uint64_t>(VulkanGuiConsumerStatus::RECORDED))
    return;
  // Bridge return statuses have stable enum values. Classify whether the
  // named next edge can run now from this exact result; do not infer it from
  // the executor's broad state alone. Pool slot availability is separately
  // recorded per-slot by event 347.
  uint64_t availability = nextEdgeAvailability;
  if (pending)
    availability = 1;
  else if (availability == 0)
  {
    bool edgeAvailable = false;
    switch (site)
    {
      case 1: case 2: case 4: case 5:
        edgeAvailable = result == static_cast<uint64_t>(VulkanGuiFrameStatus::SUCCESS) ||
                        (site == 2 && result == static_cast<uint64_t>(VulkanGuiFrameStatus::NO_WORK));
        break;
      case 3:
        edgeAvailable = result == static_cast<uint64_t>(VulkanGuiConsumerStatus::RECORDED);
        break;
      case 6:
        edgeAvailable = result != static_cast<uint64_t>(VulkanGuiConsumerStatus::PENDING);
        break;
      case 7: case 9:
        edgeAvailable = result == static_cast<uint64_t>(VulkanGuiTargetPoolStatus::ACQUIRED);
        break;
      case 8: case 10: case 11: case 12: case 13: case 14: case 15:
        edgeAvailable = result != 0 && result != std::numeric_limits<uint64_t>::max();
        break;
      default:
        break;
    }
    availability = edgeAvailable ? 2 : 1;
    if (!edgeAvailable && missingAvailabilityFact == 0)
      missingAvailabilityFact = site == 1 || site == 2 || site == 4 || site == 5 || site == 6
                                    ? 2 /* exact downstream/executor predicate event */
                                    : 3 /* bridge return predicate failed; caller owns repair */;
  }
  const uint64_t missingFact = availability == 0 ? missingAvailabilityFact : 0;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::GUI_OUTPUT_LIFECYCLE,
      KODI::UTILS::FlightEvent::STATE,
      static_cast<uint16_t>(availability | (asynchronous ? 4 : 0)), 343,
      {KODI::UTILS::CurrentFlightDiagnosticOpportunityIdentity(), site, result,
       static_cast<uint64_t>(before), static_cast<uint64_t>(after),
       // Bit 0 means pool object present, not that a slot is currently free.
       static_cast<uint64_t>(poolAvailable) | (static_cast<uint64_t>(leaseValid) << 1) |
           (static_cast<uint64_t>(pool && pool->HasCurrentContent()) << 2) |
           (static_cast<uint64_t>(pool && pool->HasDefinedContent()) << 3),
       missingFact, pending,
       dependencyToken ? dependencyToken : std::numeric_limits<uint64_t>::max(),
       targetGeneration ? targetGeneration : std::numeric_limits<uint64_t>::max(), nextEdge,
       static_cast<uint64_t>(asynchronous) |
           (static_cast<uint64_t>(asynchronous &&
                                  (site == 6 ||
                                   site == 11 || site == 12 ||
                                   (site == 2 && before ==
                                                     VulkanGuiFrameExecutorState::FRAME_PENDING)))
            << 1)});
}
#define RecordGuiBridgeReturn(...) RecordGuiBridgeReturnImpl(m_pool, __VA_ARGS__)

} // namespace

VulkanGuiFrameStatus VulkanGuiFrameBridge::BeginFrame() noexcept
{
  const auto before = State();
  if (!m_consumer)
  {
    RecordGuiBridgeReturn(1, static_cast<uint64_t>(VulkanGuiFrameStatus::INVALID_EXECUTOR),
                          before, State(), m_pool != nullptr, false, false, 0, 0, 1, false);
    return VulkanGuiFrameStatus::INVALID_EXECUTOR;
  }
  // The executor holds one frame at a time and is reconciled by Poll, which otherwise runs only
  // during native frame progression. A previous frame whose GPU work has finished since then
  // would still read as pending and refuse this frame until the next pass. Reconcile it first;
  // Poll is idempotent lifetime reconciliation and leaves a completed lease for its taker.
  if (State() == VulkanGuiFrameExecutorState::FRAME_PENDING)
    static_cast<void>(Poll());
  const auto result = m_pool ? m_consumer->BeginFrame(*m_pool) : m_consumer->BeginFrame();
  RecordGuiBridgeReturn(1, static_cast<uint64_t>(result), before, State(), m_pool != nullptr,
                        m_completedLease && m_completedLease->IsValid(), false, 0, 0,
                        result == VulkanGuiFrameStatus::SUCCESS ? 1 : 2, false);
  return result;
}

VulkanGuiFrameStatus VulkanGuiFrameBridge::MaterializeInitialContent() noexcept
{
  const auto before = State();
  if (!m_consumer || !m_pool)
  {
    RecordGuiBridgeReturn(2, static_cast<uint64_t>(VulkanGuiFrameStatus::INVALID_EXECUTOR),
                          before, State(), m_pool != nullptr, false, false, 0, 0, 1, false);
    return VulkanGuiFrameStatus::INVALID_EXECUTOR;
  }
  if (HasDefinedContent())
  {
    RecordGuiBridgeReturn(2, static_cast<uint64_t>(VulkanGuiFrameStatus::NO_WORK), before,
                          State(), true, m_completedLease && m_completedLease->IsValid(),
                          false, 0, 0, 3, false);
    return VulkanGuiFrameStatus::NO_WORK;
  }
  const auto state = m_consumer->State();
  if (state != VulkanGuiFrameExecutorState::READY &&
      state != VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE)
  {
    const auto transaction = m_consumer->Transaction();
    RecordGuiBridgeReturn(2, static_cast<uint64_t>(VulkanGuiFrameStatus::TARGET_NOT_READY),
                          before, State(), true, false, state == VulkanGuiFrameExecutorState::FRAME_PENDING,
                          transaction.completionToken.timelineValue,
                          transaction.targetGeneration, 4,
                          state == VulkanGuiFrameExecutorState::FRAME_PENDING);
    return VulkanGuiFrameStatus::TARGET_NOT_READY;
  }

  const auto begin = m_consumer->BeginInitialMaterializationFrame(*m_pool);
  if (begin != VulkanGuiFrameStatus::SUCCESS)
  {
    RecordGuiBridgeReturn(2, static_cast<uint64_t>(begin), before, State(), true, false,
                          false, 0, 0, 2, false);
    return begin;
  }
  const auto result = m_consumer->EndFrame(*m_pool);
  const auto transaction = m_consumer->Transaction();
  RecordGuiBridgeReturn(2, static_cast<uint64_t>(result), before, State(), true, false,
                        result == VulkanGuiFrameStatus::SUCCESS,
                        transaction.completionToken.timelineValue,
                        transaction.targetGeneration,
                        result == VulkanGuiFrameStatus::SUCCESS ? 4 : 2,
                        result == VulkanGuiFrameStatus::SUCCESS);
  return result;
}

void VulkanGuiFrameBridge::SetAbortEmptyFrame(bool enabled) noexcept
{
  if (m_consumer)
    m_consumer->SetAbortEmptyFrame(enabled);
}

VulkanGuiConsumerStatus VulkanGuiFrameBridge::ConsumeDrawItem(
    const GUITextureDrawItem& item) noexcept
{
  const auto before = State();
  const auto result = m_consumer ? m_consumer->ConsumeDrawItem(item) : VulkanGuiConsumerStatus::FAILED;
  RecordGuiBridgeReturn(3, static_cast<uint64_t>(result), before, State(), m_pool != nullptr,
                        m_completedLease && m_completedLease->IsValid(), false, 0, 0,
                        result == VulkanGuiConsumerStatus::RECORDED ? 1 : 2, false);
  return result;
}

VulkanGuiFrameStatus VulkanGuiFrameBridge::EndFrame() noexcept
{
  const auto before = State();
  if (!m_consumer)
  {
    RecordGuiBridgeReturn(4, static_cast<uint64_t>(VulkanGuiFrameStatus::INVALID_EXECUTOR),
                          before, State(), m_pool != nullptr, false, false, 0, 0, 1, false);
    return VulkanGuiFrameStatus::INVALID_EXECUTOR;
  }
  const auto result = m_pool ? m_consumer->EndFrame(*m_pool) : m_consumer->EndFrame();
  const auto transaction = m_consumer->Transaction();
  RecordGuiBridgeReturn(4, static_cast<uint64_t>(result), before, State(), m_pool != nullptr,
                        m_completedLease && m_completedLease->IsValid(),
                        result == VulkanGuiFrameStatus::SUCCESS,
                        transaction.completionToken.timelineValue,
                        transaction.targetGeneration,
                        result == VulkanGuiFrameStatus::SUCCESS ? 4 : 2,
                        result == VulkanGuiFrameStatus::SUCCESS);
  return result;
}

VulkanGuiFrameStatus VulkanGuiFrameBridge::CancelFrame() noexcept
{
  const auto before = State();
  if (!m_consumer)
  {
    RecordGuiBridgeReturn(5, static_cast<uint64_t>(VulkanGuiFrameStatus::INVALID_EXECUTOR),
                          before, State(), m_pool != nullptr, false, false, 0, 0, 1, false);
    return VulkanGuiFrameStatus::INVALID_EXECUTOR;
  }
  const auto result = m_pool ? m_consumer->CancelFrame(*m_pool) : m_consumer->CancelFrame();
  RecordGuiBridgeReturn(5, static_cast<uint64_t>(result), before, State(), m_pool != nullptr,
                        m_completedLease && m_completedLease->IsValid(), false, 0, 0,
                        result == VulkanGuiFrameStatus::SUCCESS ? 1 : 2, false);
  return result;
}

VulkanGuiConsumerStatus VulkanGuiFrameBridge::Poll() noexcept
{
  const auto before = State();
  if (!m_consumer)
  {
    RecordGuiBridgeReturn(6, static_cast<uint64_t>(VulkanGuiConsumerStatus::FAILED), before,
                          State(), m_pool != nullptr, false, false, 0, 0, 1, false);
    return VulkanGuiConsumerStatus::FAILED;
  }
  if (!m_pool)
  {
    const auto transaction = m_consumer->Transaction();
    const auto result = m_consumer->Poll();
    RecordGuiBridgeReturn(6, static_cast<uint64_t>(result), before, State(), false, false,
                          result == VulkanGuiConsumerStatus::PENDING,
                          transaction.completionToken.timelineValue,
                          transaction.targetGeneration,
                          result == VulkanGuiConsumerStatus::PENDING ? 4 : 1,
                          result == VulkanGuiConsumerStatus::PENDING);
    return result;
  }

  const auto transaction = m_consumer->Transaction();
  const auto status = m_consumer->Poll(*m_pool, m_completedLease);
  // A completed GUI lease can be in consumer-pending state independently of
  // the executor's next frame. Poll the pool on every progress step so a
  // full pool does not prevent the application from making progress.
  static_cast<void>(m_pool->Poll());
  RecordGuiBridgeReturn(6, static_cast<uint64_t>(status), before, State(), true,
                        m_completedLease && m_completedLease->IsValid(),
                        status == VulkanGuiConsumerStatus::PENDING,
                        transaction.completionToken.timelineValue,
                        transaction.targetGeneration,
                        status == VulkanGuiConsumerStatus::PENDING ? 4 : 1,
                        status == VulkanGuiConsumerStatus::PENDING);
  return status;
}

bool VulkanGuiFrameBridge::ReconcileCompletedFrame(
    const VulkanCompletionToken& completion) noexcept
{
  if (!m_pool || !m_consumer || !completion.IsValid() ||
      State() != VulkanGuiFrameExecutorState::FRAME_PENDING ||
      m_consumer->Transaction().completionToken != completion)
    return false;

  // Poll owns the actual completion check and exact pool publication. A notification alone
  // cannot publish content. Incomplete content follows the normal reconstruction contract.
  const auto status = Poll();
  return State() == VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE &&
         (status == VulkanGuiConsumerStatus::RECORDED ||
          status == VulkanGuiConsumerStatus::INCOMPLETE);
}

std::optional<VulkanGuiCompletedTargetLease> VulkanGuiFrameBridge::TakeCompletedLease() noexcept
{
  if (!m_completedLease)
  {
    const auto state = State();
    const auto transaction = m_consumer ? m_consumer->Transaction() : VulkanGuiFrameTransaction{};
    const bool asynchronous = state == VulkanGuiFrameExecutorState::FRAME_PENDING;
    const bool currentContent = m_pool && m_pool->HasCurrentContent();
    RecordGuiBridgeReturn(11, 0, state, state, m_pool != nullptr, false, asynchronous,
                          asynchronous ? transaction.completionToken.timelineValue : 0,
                          asynchronous ? transaction.targetGeneration : 0,
                          asynchronous ? 4 : currentContent ? 2 : 3, asynchronous,
                          asynchronous || currentContent ? (asynchronous ? 1 : 2) : 0,
                          asynchronous || currentContent ? 0 : 4);
    return std::nullopt;
  }
  auto result = std::move(m_completedLease);
  m_completedLease.reset();
  const auto identity = result->Identity();
  RecordGuiBridgeReturn(11, 1, State(), State(), m_pool != nullptr,
                        result->IsValid(), false, 0, identity.targetGeneration, 1, false);
  return result;
}

VulkanGuiTargetPoolStatus VulkanGuiFrameBridge::ReleaseUnpresentedContentLease(
    VulkanGuiTargetSlotIdentity& releasedIdentity) noexcept
{
  releasedIdentity = {};
  if (!m_pool)
  {
    RecordGuiBridgeReturn(7, static_cast<uint64_t>(VulkanGuiTargetPoolStatus::INVALID_LEASE),
                          State(), State(), false, false, false, 0, 0, 1, false);
    return VulkanGuiTargetPoolStatus::INVALID_LEASE;
  }
  if (m_completedLease && m_completedLease->IsValid())
  {
    releasedIdentity = m_completedLease->Identity();
    const auto status = m_pool->ReleaseUnconsumed(*m_completedLease);
    if (status == VulkanGuiTargetPoolStatus::ACQUIRED)
      m_completedLease.reset();
    RecordGuiBridgeReturn(7, static_cast<uint64_t>(status), State(), State(), true,
                          m_completedLease && m_completedLease->IsValid(), false, 0,
                          releasedIdentity.targetGeneration, 1, false);
    return status;
  }
  m_completedLease.reset();

  auto currentContent = m_pool->AcquireCurrentContentLease();
  if (!currentContent)
  {
    RecordGuiBridgeReturn(7, static_cast<uint64_t>(VulkanGuiTargetPoolStatus::INVALID_LEASE),
                          State(), State(), true, false, false, 0, 0, 2, false);
    return VulkanGuiTargetPoolStatus::INVALID_LEASE;
  }
  releasedIdentity = currentContent->Identity();
  const auto status = m_pool->ReleaseUnconsumed(*currentContent);
  RecordGuiBridgeReturn(7, static_cast<uint64_t>(status), State(), State(), true, false,
                        false, 0, releasedIdentity.targetGeneration, 1, false);
  return status;
}

std::optional<VulkanGuiRetainedContentLeaseIdentity>
VulkanGuiFrameBridge::ObserveRetainableCurrentContent(
    VulkanGuiRetainedContentQualification* qualification) const noexcept
{
  if (qualification)
  {
    qualification->evaluatedMask |= uint64_t{1} << 2;
    if (m_completedLease)
      qualification->passedMask |= uint64_t{1} << 2;
    qualification->evaluatedMask |= uint64_t{1} << 3;
    if (m_completedLease && m_completedLease->IsValid())
      qualification->passedMask |= uint64_t{1} << 3;
  }
  if (!m_pool || !m_completedLease || !m_completedLease->IsValid())
  {
    RecordGuiBridgeReturn(8, std::numeric_limits<uint64_t>::max(), State(), State(),
                          m_pool != nullptr, false, false, 0, 0, 2, false);
    return std::nullopt;
  }
  const auto observed = m_pool->ObserveRetainableCurrentContent(*m_completedLease, qualification);
  RecordGuiBridgeReturn(8, observed ? 1 : 0, State(), State(), true,
                        m_completedLease->IsValid(), false, 0,
                        m_completedLease->Identity().targetGeneration,
                        observed ? 1 : 2, false);
  return observed;
}

VulkanGuiTargetPoolStatus VulkanGuiFrameBridge::ReleaseRetainedCurrentContent(
    const VulkanGuiRetainedContentLeaseIdentity& identity) noexcept
{
  if (!m_pool || !m_completedLease || !m_completedLease->IsValid())
  {
    RecordGuiBridgeReturn(9, static_cast<uint64_t>(VulkanGuiTargetPoolStatus::INVALID_LEASE),
                          State(), State(), m_pool != nullptr, false, false, 0, 0, 2, false);
    return VulkanGuiTargetPoolStatus::INVALID_LEASE;
  }
  const auto status = m_pool->ReleaseRetainedCurrentContent(*m_completedLease, identity);
  if (status == VulkanGuiTargetPoolStatus::ACQUIRED)
    m_completedLease.reset();
  RecordGuiBridgeReturn(9, static_cast<uint64_t>(status), State(), State(), true,
                        m_completedLease && m_completedLease->IsValid(), false, 0,
                        identity.content.target.targetGeneration, 1, false);
  return status;
}

std::optional<VulkanGuiCurrentContentIdentity> VulkanGuiFrameBridge::ObserveCurrentContent() const noexcept
{
  if (m_completedLease)
  {
    const auto view = m_completedLease->View();
    if (!view.IsValid())
      return std::nullopt;
    return VulkanGuiCurrentContentIdentity{
        view.Identity(), view.ContentGeneration(), view.ImageGeneration(),
        view.NavigationMutationIdentity(), view.InputIdentity(), view.ApplicationIteration(),
        view.NavigationEventWatermark(), view.WatermarkInputIdentity(),
        view.WatermarkApplicationIteration()};
  }
  return m_pool ? m_pool->CurrentContentIdentity() : std::nullopt;
}

std::optional<VulkanGuiCompletedTargetLease> VulkanGuiFrameBridge::AcquireCurrentLease() noexcept
{
  if (m_completedLease)
  {
    auto result = TakeCompletedLease();
    const auto identity = result ? result->Identity() : VulkanGuiTargetSlotIdentity{};
    RecordGuiBridgeReturn(10, result ? 1 : 0, State(), State(), m_pool != nullptr,
                          result && result->IsValid(), false, 0, identity.targetGeneration,
                          result ? 1 : 2, false);
    return result;
  }
  auto result = m_pool ? m_pool->AcquireCurrentContentLease() : std::nullopt;
  const auto identity = result ? result->Identity() : VulkanGuiTargetSlotIdentity{};
  RecordGuiBridgeReturn(10, result ? 1 : 0, State(), State(), m_pool != nullptr,
                        result && result->IsValid(), false, 0, identity.targetGeneration,
                        result ? 1 : 2, false);
  return result;
}

bool VulkanGuiFrameBridge::ConsumeFullReconstructionRequest() noexcept
{
  const bool result = m_pool && m_pool->ConsumeFullReconstructionRequest();
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    const auto state = State();
    RecordGuiBridgeReturn(13, result, state, state, m_pool != nullptr,
                          m_completedLease && m_completedLease->IsValid(), false, 0, 0,
                          result ? 1 : 2, false, result ? 2 : 1, 0);
  }
  return result;
}

bool VulkanGuiFrameBridge::HasCurrentContent() const noexcept
{
  const auto result = (m_completedLease && m_completedLease->IsValid()) ||
                      (m_pool && m_pool->HasCurrentContent());
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    const auto state = State();
    RecordGuiBridgeReturn(14, result, state, state, m_pool != nullptr,
                          m_completedLease && m_completedLease->IsValid(), false, 0, 0,
                          result ? 1 : 2, false, result ? 2 : 1, 0);
  }
  return result;
}

bool VulkanGuiFrameBridge::HasDefinedContent() const noexcept
{
  const auto result = (m_completedLease && m_completedLease->IsValid()) ||
                      (m_pool && m_pool->HasDefinedContent());
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    const auto state = State();
    RecordGuiBridgeReturn(15, result, state, state, m_pool != nullptr,
                          m_completedLease && m_completedLease->IsValid(), false, 0, 0,
                          result ? 1 : 2, false, result ? 2 : 1, 0);
  }
  return result;
}

std::optional<VulkanCompletedDrawTarget> VulkanGuiFrameBridge::TakeCompletedTarget() noexcept
{
  const auto before = State();
  auto result = m_consumer ? m_consumer->TakeCompletedTarget() : std::nullopt;
  const auto transaction = m_consumer ? m_consumer->Transaction() : VulkanGuiFrameTransaction{};
  const bool asynchronous = !result && before == VulkanGuiFrameExecutorState::FRAME_PENDING;
  RecordGuiBridgeReturn(12, result ? 1 : 0, before, State(), m_pool != nullptr,
                        m_completedLease && m_completedLease->IsValid(), asynchronous,
                        asynchronous ? transaction.completionToken.timelineValue : 0,
                        result ? result->targetGeneration :
                            asynchronous ? transaction.targetGeneration : 0,
                        result ? 1 : asynchronous ? 4 : 2, asynchronous,
                        result || asynchronous ? (asynchronous ? 1 : 2) : 0,
                        result || asynchronous ? 0 : 5);
  return result;
}

VulkanGuiFrameExecutorState VulkanGuiFrameBridge::State() const noexcept
{
  return m_consumer ? m_consumer->State() : VulkanGuiFrameExecutorState::CONTAINED;
}

void VulkanGuiFrameBridge::PrepareForTerminalTeardown() noexcept
{
  // Return the bridge's exact completed-content reader while its target-pool owner is live,
  // then transfer any accepted executor work into the foundation's deferred retirement owner.
  m_completedLease.reset();
  if (m_consumer)
    m_consumer->PrepareForTerminalTeardown();
  m_consumer = nullptr;
  m_pool = nullptr;
}

} // namespace KODI::RENDERING::VULKAN

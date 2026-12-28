#pragma once

#include "../VulkanLibplaceboRenderTargetProvider.h"
#include "../VulkanCompositionColor.h"
#include "../VulkanNativeRuntimeBuilder.h"
#include "../VulkanVideoRenderTargetPreparation.h"
#include "../VulkanVideoRenderer.h"
#include "../VulkanVideoDiagnosticMode.h"
#include "application/ApplicationPresentationPolicy.h"
#include "application/ApplicationComponents.h"
#include "ServiceBroker.h"
#include "VulkanNativeRuntimeTestUtilities.h"
#include "VulkanNativeGraphTestFixture.h"
#include "VulkanRuntimeExecutionAuthorityTestAccess.h"
#include "messaging/ApplicationMessenger.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoColorStateFFmpeg.h"
#include "cores/VideoPlayer/Process/wayland/ProcessInfoWayland.h"
#include "cores/VideoPlayer/PresentationTargetAuthority.h"
#include "cores/VideoPlayer/VideoScanPresentationPolicyAdapter.h"
#include "cores/VideoPlayer/VideoOutputPreparationCollector.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboHdr10PlusCapability.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboImportedResource.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderParamsBuilder.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderTarget.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/RendererWork.h"
#include "cores/VideoPlayer/VideoSignalEnvelopePolicy.h"
#include "cores/VideoPlayer/DVDClock.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "cores/VideoPlayer/PlaybackOutputAdmission.h"
#include "cores/VideoPlayer/VideoPlayerVideo.h"
#include "cores/VideoPlayer/DVDOverlayContainer.h"
#include "cores/VideoPlayer/test/VideoPlayerVideoTestAccess.h"
#include "windowing/wayland/ImageDescriptionPreparation.h"
#include "windowing/wayland/WinEventsWayland.h"
#include "windowing/GraphicContext.h"
#include "windowing/wayland/WinSystemWaylandVulkan.h"
#include "windowing/wayland/test/WaylandVulkanOutputRealizationTestAccess.h"
#include "rendering/vulkan/test/VulkanGuiTextureTestRenderSystem.h"
#include "guilib/Texture.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "utils/TimeUtils.h"
#include "utils/FlightRecorder.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <libplacebo/shaders.h>

using namespace KODI::RENDERING::VULKAN;

namespace KODI::RENDERING::VULKAN::TEST
{
class VulkanRuntimeVideoGraphTestAccess final
{
public:
  static VulkanLibplaceboProducerBundle& Producer(VulkanRuntimeVideoGraph& graph)
  {
    return *graph.m_producer;
  }

  static const VulkanLibplaceboProducerBundle& Producer(const VulkanRuntimeVideoGraph& graph)
  {
    return *graph.m_producer;
  }

  //! Seeds the retained-source record a completed joined write leaves for its renderer slot.
  static void SeedRetainedJoinedSource(VulkanRuntimeVideoGraph& graph,
                                       const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
                                       bool direct,
                                       bool retiring = false)
  {
    VulkanRuntimeVideoGraph::DeferredJoinedSource source;
    source.ticket = ticket;
    source.attempted = true;
    source.retiring = retiring;
    source.direct = direct;
    graph.m_retainedJoinedSources[ticket.handle.index] = std::move(source);
  }

  static void ClearRetainedJoinedSources(VulkanRuntimeVideoGraph& graph)
  {
    graph.m_retainedJoinedSources.clear();
  }

  static std::unique_lock<std::mutex> LockPreparedReadForTesting(VulkanRuntimeVideoGraph& graph)
  {
    return std::unique_lock<std::mutex>{graph.m_preparationReadMutex};
  }

  static void SetNextExactReadStatusForTesting(VulkanRuntimeVideoGraph& graph,
                                               VulkanCompletedVideoTargetReadStatus status)
  {
    graph.m_testNextExactReadStatus = status;
  }

  static std::unique_lock<std::mutex> LockCanonicalSourceLifetimeAuthority(
      VulkanRuntimeVideoGraph& graph)
  {
    return std::unique_lock<std::mutex>{graph.m_sourceLifetimeMutex};
  }

  static std::optional<VideoPictureIdentity> PublicationSourceAuthority(
      const VulkanRuntimeVideoGraph& graph)
  {
    return graph.m_publicationSourceAuthority;
  }

  static std::optional<VideoSourceLifetimeIdentity> CanonicalSourceLifetimeAuthority(
      VulkanRuntimeVideoGraph& graph)
  {
    std::lock_guard lock(graph.m_sourceLifetimeMutex);
    return graph.m_canonicalSourceLifetimeAuthority;
  }

  static uint64_t CanonicalSourceLifetimeAuthorityGeneration(VulkanRuntimeVideoGraph& graph)
  {
    std::lock_guard lock(graph.m_sourceLifetimeMutex);
    return graph.m_canonicalSourceLifetimeAuthorityGeneration;
  }

  static std::optional<VideoPictureIdentity> PendingSubmissionSource(
      const VulkanRuntimeVideoGraph& graph)
  {
    return graph.m_pendingSubmission ? std::optional{graph.m_pendingSubmission->identity}
                                     : std::nullopt;
  }

  static std::optional<RenderFrameHandle> PendingSubmissionHandle(
      const VulkanRuntimeVideoGraph& graph)
  {
    return graph.m_pendingSubmission ? std::optional{graph.m_pendingSubmission->handle}
                                     : std::nullopt;
  }

  static void SetSoftwareImporter(
      VulkanRuntimeVideoGraph& graph,
      std::unique_ptr<KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter> importer)
  {
    graph.m_softwareImporter = std::move(importer);
  }
};
} // namespace KODI::RENDERING::VULKAN::TEST

namespace
{
class CRuntimeProgressGuiComponent final : public CGUIComponent
{
public:
  CRuntimeProgressGuiComponent() : CGUIComponent(false)
  {
    m_pWindowManager = std::make_unique<CGUIWindowManager>();
  }
  ~CRuntimeProgressGuiComponent() override { m_pWindowManager.reset(); }
};

class CScopedRuntimeProgressGuiRegistration
{
public:
  CScopedRuntimeProgressGuiRegistration() : m_previous(CServiceBroker::GetGUI())
  {
    CServiceBroker::RegisterGUI(&m_component);
  }
  ~CScopedRuntimeProgressGuiRegistration()
  {
    if (m_previous)
      CServiceBroker::RegisterGUI(m_previous);
    else
      CServiceBroker::UnregisterGUI();
  }

private:
  CGUIComponent* const m_previous;
  CRuntimeProgressGuiComponent m_component;
};

//! Holds the prepared-read mutex on a different thread until the test releases it. This exercises
//! the real nonblocking mutex contention path without recursively try-locking std::mutex from its
//! owning thread.
class CScopedVulkanPreparedReadContention final
{
public:
  explicit CScopedVulkanPreparedReadContention(VulkanRuntimeVideoGraph& graph)
    : m_thread([this, &graph]
      {
        auto preparedReadLock =
            KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::
                LockPreparedReadForTesting(graph);
        {
          std::lock_guard lock(m_mutex);
          m_held = true;
        }
        m_condition.notify_one();
        std::unique_lock lock(m_mutex);
        m_condition.wait(lock, [this] { return m_release; });
      })
  {
    std::unique_lock lock(m_mutex);
    m_condition.wait(lock, [this] { return m_held; });
  }

  ~CScopedVulkanPreparedReadContention()
  {
    {
      std::lock_guard lock(m_mutex);
      m_release = true;
    }
    m_condition.notify_one();
    if (m_thread.joinable())
      m_thread.join();
  }

  CScopedVulkanPreparedReadContention(const CScopedVulkanPreparedReadContention&) = delete;
  CScopedVulkanPreparedReadContention& operator=(
      const CScopedVulkanPreparedReadContention&) = delete;

  [[nodiscard]] bool IsHeld() const noexcept { return m_held; }

private:
  std::mutex m_mutex;
  std::condition_variable m_condition;
  bool m_held{};
  bool m_release{};
  std::thread m_thread;
};

//! Holds the graph's real operation claim on another thread until the test releases it. This
//! verifies owner retry at the graph transaction boundary without recursively claiming on the
//! caller thread.
class CScopedVulkanGraphOperationContention final
{
public:
  explicit CScopedVulkanGraphOperationContention(VulkanRuntimeVideoGraph& graph)
    : m_thread([this, &graph]
      {
        VulkanRuntimeVideoGraph::OperationClaim claim;
        const auto status = graph.TryAcquireOperationClaim(claim);
        {
          std::lock_guard lock(m_mutex);
          m_status = status;
          m_ready = true;
        }
        m_condition.notify_one();
        if (status != VulkanRuntimeVideoGraph::OperationClaimStatus::ACQUIRED)
          return;

        std::unique_lock lock(m_mutex);
        m_condition.wait(lock, [this] { return m_release; });
      })
  {
    std::unique_lock lock(m_mutex);
    m_condition.wait(lock, [this] { return m_ready; });
  }

  ~CScopedVulkanGraphOperationContention()
  {
    {
      std::lock_guard lock(m_mutex);
      m_release = true;
    }
    m_condition.notify_one();
    if (m_thread.joinable())
      m_thread.join();
  }

  CScopedVulkanGraphOperationContention(const CScopedVulkanGraphOperationContention&) = delete;
  CScopedVulkanGraphOperationContention& operator=(
      const CScopedVulkanGraphOperationContention&) = delete;

  [[nodiscard]] bool IsHeld() const noexcept
  {
    return m_status == VulkanRuntimeVideoGraph::OperationClaimStatus::ACQUIRED;
  }

private:
  std::mutex m_mutex;
  std::condition_variable m_condition;
  VulkanRuntimeVideoGraph::OperationClaimStatus m_status{
      VulkanRuntimeVideoGraph::OperationClaimStatus::BUSY};
  bool m_ready{};
  bool m_release{};
  std::thread m_thread;
};

VulkanRuntimeFrameInput::VideoFrame MakeCanonicalVideoFrameFromPublishedResource(
    VulkanRuntimeBundle& bundle,
    const VideoPictureIdentity& frameSource,
    const VideoPictureIdentity& publishedSource,
    VulkanRuntimeVideoGraph* exactVideoGraph);

[[maybe_unused]] VulkanRuntimeFrameInput::VideoFrame MakeCanonicalVideoFrame(
    VulkanRuntimeBundle& bundle,
    const VideoPictureIdentity& source,
    VulkanRuntimeVideoGraph* exactVideoGraph = nullptr)
{
  return MakeCanonicalVideoFrameFromPublishedResource(bundle, source, source, exactVideoGraph);
}

VulkanRuntimeFrameInput::VideoFrame MakeCanonicalVideoFrameFromPublishedResource(
    VulkanRuntimeBundle& bundle,
    const VideoPictureIdentity& frameSource,
    const VideoPictureIdentity& publishedSource,
    VulkanRuntimeVideoGraph* exactVideoGraph = nullptr)
{
  VulkanRuntimeFrameInput::VideoFrame frame;
  auto* videoGraph = exactVideoGraph ? exactVideoGraph : bundle.VideoGraph();
  const auto* published = videoGraph ? KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(*videoGraph).Publication().FindExact(publishedSource)
                                     : nullptr;
  const auto* composition = bundle.CompositionGraph();
  if (!published || !composition || !published->IsStructurallyValid())
    return frame;

  const auto outputExtent = composition->Extent();
  const auto& resourceExtent = published->extent;
  const auto& targetIdentity = bundle.OutputPresentationTargetIdentity();
  const auto targetGeneration = bundle.OutputPresentationTargetGeneration();
  if (!targetIdentity.IsValid() || targetGeneration == 0)
    return frame;

  frame.source = frameSource;
  frame.rendererExecutionGeneration =
      published->workTicket ? published->workTicket->rendererExecutionGeneration : 7;
  frame.runtimeGeneration = bundle.Generation();
  if (frameSource == publishedSource)
    frame.workTicket = published->workTicket;
  frame.geometry = KODI::VIDEO::ResolvedPresentationGeometry{
      frameSource,
      {1},
      targetIdentity,
      {targetGeneration},
      {published->targetGeneration, published->imageGeneration},
      {resourceExtent.width, resourceExtent.height},
      {outputExtent.width, outputExtent.height},
      {0, 0, static_cast<double>(resourceExtent.width),
       static_cast<double>(resourceExtent.height)},
      {0, 0, static_cast<double>(resourceExtent.width),
       static_cast<double>(resourceExtent.height)},
      {0, 0, static_cast<double>(outputExtent.width),
       static_cast<double>(outputExtent.height)},
      KODI::VIDEO::VideoQuarterTurn::DEG_0,
      KODI::VIDEO::VideoSpatialWarp::LINEAR,
      {0, 0, outputExtent.width, outputExtent.height},
      true};
  const auto placement = MakeVulkanCompositionVideoPlacement(*frame.geometry, outputExtent);
  if (placement)
    frame.placement = *placement;
  return frame;
}
} // namespace

class CScopedVulkanTestProcessThread final
{
public:
  CScopedVulkanTestProcessThread()
    : m_previous(CServiceBroker::GetAppMessenger()),
      m_messenger(std::make_shared<KODI::MESSAGING::CApplicationMessenger>())
  {
    m_messenger->SetProcessThread(std::this_thread::get_id());
    CServiceBroker::RegisterAppMessenger(m_messenger);
  }

  ~CScopedVulkanTestProcessThread()
  {
    if (m_previous)
      CServiceBroker::RegisterAppMessenger(m_previous);
    else
      CServiceBroker::UnregisterAppMessenger();
  }

private:
  std::shared_ptr<KODI::MESSAGING::CApplicationMessenger> m_previous;
  std::shared_ptr<KODI::MESSAGING::CApplicationMessenger> m_messenger;
};

class CScopedApplicationPresentationPolicy final
{
public:
  explicit CScopedApplicationPresentationPolicy(bool hdrGuiOutputSupported)
    : m_policy(CServiceBroker::GetAppComponents().GetComponent<CApplicationPresentationPolicy>()),
      m_previousGuiMode(m_policy->GetGuiOutputMode()),
      m_previousContent(m_policy->GetContentRequirement()),
      m_hdrGuiOutputSupported(hdrGuiOutputSupported)
  {
    static_cast<void>(m_policy->SetContentRequirement(KODI::WINDOWING::RuntimeContentRequirement::NONE));
    static_cast<void>(m_policy->SetGuiOutputMode(GuiOutputMode::SDR, m_hdrGuiOutputSupported));
  }

  ~CScopedApplicationPresentationPolicy()
  {
    static_cast<void>(m_policy->SetGuiOutputMode(m_previousGuiMode, m_hdrGuiOutputSupported));
    static_cast<void>(m_policy->SetContentRequirement(m_previousContent));
  }

  CApplicationPresentationPolicy& Get() const { return *m_policy; }

private:
  std::shared_ptr<CApplicationPresentationPolicy> m_policy;
  GuiOutputMode m_previousGuiMode;
  KODI::WINDOWING::RuntimeContentRequirement m_previousContent;
  bool m_hdrGuiOutputSupported;
};

class CTestVulkanNativeTransportAccess final
{
public:
  static KODI::VIDEO::VideoOutputCoordinator& Coordinator(
      KODI::VIDEO::VideoOutputAuthority& authority)
  {
    return authority.m_coordinator;
  }

  // Simulate an earlier target on the same live feedback grid without changing
  // the current frame, queue, producer, or scheduler observation identity.
  static bool AgeSelectionTargetForTesting(
      CRenderManager& manager, const KODI::VIDEO::EarlyVideoSelectionWindow& expected,
      int64_t refreshNs)
  {
    std::unique_lock stateLock(manager.m_statelock);
    std::unique_lock presentationLock(manager.m_presentlock);
    if (!manager.m_earlyVideoSelection || *manager.m_earlyVideoSelection != expected ||
        refreshNs <= 0 || expected.targetVblankNs <= refreshNs)
      return false;
    manager.m_earlyVideoSelection->targetVblankNs -= refreshNs;
    return true;
  }

  static std::optional<KODI::VIDEO::OutputImageDescriptionPreparationPublication>
  StoredOutputImageDescriptionPreparation(CRenderManager& manager)
  {
    std::lock_guard presentationLock(manager.m_presentlock);
    std::lock_guard authorityLock(manager.m_outputPreparationAuthority.m_mutex);
    const auto& metadata = manager.m_outputPreparationAuthority.m_collector.m_metadata;
    return metadata ? std::optional{metadata->publication} : std::nullopt;
  }

  static bool ActiveRuntimeMetadataFor(
      CRenderManager& manager,
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command,
      const KODI::VIDEO::OutputImageDescriptionContract& description)
  {
    std::lock_guard lock(manager.m_outputAuthorityMutex);
    return manager.m_outputAuthority.HasActiveRuntimeMetadataFor(command, description);
  }

  template<typename Mutator>
  static bool RejectsMutatedActiveMetadataBinding(
      CRenderManager& manager,
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command,
      const KODI::VIDEO::OutputImageDescriptionContract& description,
      Mutator&& mutate)
  {
    std::lock_guard lock(manager.m_outputAuthorityMutex);
    auto& observer = manager.m_outputAuthority;
    auto& bindings = observer.m_ownerBindings;
    const auto* const activeBinding = observer.MetadataOwnerBinding();
    const auto binding = std::find_if(bindings.begin(), bindings.end(),
                                      [activeBinding](const auto& candidate)
                                      { return &candidate == activeBinding; });
    if (binding == bindings.end())
      return false;
    const auto saved = *binding;
    std::forward<Mutator>(mutate)(*binding);
    const bool stillReused = observer.HasActiveRuntimeMetadataFor(command, description);
    *binding = saved;
    return !stillReused;
  }

  static bool UnInit(CRenderManager& manager)
  {
    return manager.UnInit(CRenderManager::ProducersQuiesced{});
  }

  struct SlotSnapshot
  {
    int index{};
    int state{};
    RenderFrameHandle handle;
    RenderFrameHandle backendHandle;
    VideoPictureIdentity source;
    uint64_t ticket{};
    uint64_t physicallyCompletedGeneration{};
    bool retirementNotificationPending{};
    bool retiring{};
    bool free{};
    bool current{};
    bool previous{};
    std::optional<KODI::VIDEO::VideoPresentationCandidateInputRetentionLeaseIdentity>
        candidateInputRetentionLease;
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> candidateInputRetentionTicket;
  };

  static std::vector<SlotSnapshot> SlotSnapshots(CRenderManager& manager)
  {
    std::lock_guard lock(manager.m_presentlock);
    std::vector<SlotSnapshot> snapshots;
    for (int index = 1; index < manager.m_QueueSize; ++index)
    {
      const auto& slot = manager.m_slots[index];
      SlotSnapshot snapshot;
      snapshot.index = index;
      snapshot.state = static_cast<int>(slot.state);
      snapshot.backendHandle = manager.m_backendHandles[index];
      snapshot.retiring = slot.state == CRenderManager::RenderSlotState::RETIRING;
      snapshot.free = slot.state == CRenderManager::RenderSlotState::FREE;
      snapshot.current = slot.state == CRenderManager::RenderSlotState::PRESENT_CURRENT;
      snapshot.previous = slot.state == CRenderManager::RenderSlotState::PRESENT_PAST;
      snapshot.physicallyCompletedGeneration = slot.physicallyCompletedGeneration;
      snapshot.retirementNotificationPending = slot.retirementNotificationPending;
      if (const auto candidateInputRetention = slot.candidateInputRetentionLease.lock())
      {
        snapshot.candidateInputRetentionLease = candidateInputRetention->identity;
        snapshot.candidateInputRetentionTicket = candidateInputRetention->workTicket;
      }
      if (slot.presentation)
      {
        snapshot.handle = slot.presentation->handle;
        snapshot.source = slot.presentation->identity;
        snapshot.ticket = slot.presentation->workTicket
                              ? slot.presentation->workTicket->identity.value
                              : 0;
      }
      snapshots.emplace_back(snapshot);
    }
    return snapshots;
  }

  static std::optional<KODI::VIDEO::VideoOutputPreparationRequest>
  LastVideoOutputPreparationRequest(CRenderManager& manager)
  {
    std::scoped_lock lock(manager.m_rendererLifecycleMutex, manager.m_statelock,
                          manager.m_presentlock);
    return manager.m_lastVideoOutputPreparationRequest;
  }

  static uint64_t RetirementCompletionSequence(CRenderManager& manager)
  {
    std::lock_guard lock(manager.m_presentlock);
    return manager.m_retirementCompletionSequence;
  }

  static uint64_t RetirementNotificationAcknowledgementSequence(CRenderManager& manager)
  {
    std::lock_guard lock(manager.m_presentlock);
    return manager.m_retirementNotificationAcknowledgementSequence;
  }

  static std::optional<CRenderManager::RendererRetirementNotification>
  LastRetirementNotificationAcknowledgement(CRenderManager& manager)
  {
    std::lock_guard lock(manager.m_presentlock);
    return manager.m_lastRetirementNotificationAcknowledgement;
  }

  static RendererRetirementNotificationStatus LastRetirementNotificationStatus(
      CRenderManager& manager)
  {
    std::lock_guard lock(manager.m_presentlock);
    return manager.m_lastRetirementNotificationStatus;
  }

  static std::optional<CRenderManager::PresentationFrame> LastExactRetirementCompletionFrame(
      CRenderManager& manager)
  {
    std::lock_guard lock(manager.m_presentlock);
    return manager.m_lastExactRetirementCompletionFrame;
  }

  static RendererReleaseStatus LastExactRetirementCompletionStatus(
      CRenderManager& manager)
  {
    std::lock_guard lock(manager.m_presentlock);
    return manager.m_lastExactRetirementCompletionStatus;
  }

  static double NextNearDuePresentationPts(const CRenderManager& manager, double frameDuration)
  {
    return manager.m_lastRenderPts + frameDuration * 0.75;
  }

  static double LastSampledRenderPts(CRenderManager& manager)
  {
    std::lock_guard lock(manager.m_presentlock);
    return manager.m_lastRenderPts;
  }

  static double UnadjustedRenderPtsAtAnchoredLatency(CRenderManager& manager,
                                                    double anchoredLatencyUs)
  {
    const auto clock = manager.m_dvdClock.GetTimingSnapshot();
    return clock.mediaTime + DVD_MSEC_TO_TIME(manager.m_latencyTweak - manager.m_videoDelay.load()) +
           anchoredLatencyUs;
  }

  static double CurrentUnadjustedRenderPts(CRenderManager& manager)
  {
    auto* const winSystem = CServiceBroker::GetWinSystem();
    if (!winSystem)
      return DVD_NOPTS_VALUE;
    const auto clock = manager.m_dvdClock.GetTimingSnapshot();
    const auto timing = winSystem->GetFrameSelectionTiming();
    const double displayLatency = static_cast<double>(manager.m_latencyTweak) +
                                  static_cast<double>(
                                      winSystem->GetGfxContext().GetDisplayLatency()) -
                                  static_cast<double>(manager.m_videoDelay) -
                                  static_cast<double>(timing.adjustmentMs);
    const bool pauseFreezesPresentationTime =
        clock.paused && !(manager.m_pRenderer && manager.m_pRenderer->VideoBypassesFramebuffer());
    return clock.mediaTime + (pauseFreezesPresentationTime ? 0.0 : DVD_MSEC_TO_TIME(displayLatency));
  }

  static std::string SlotOwnershipSnapshot(CRenderManager& manager)
  {
    std::lock_guard lock(manager.m_presentlock);
    std::string snapshot = "queueSize=" + std::to_string(manager.m_QueueSize);
    for (int index = 1; index < manager.m_QueueSize; ++index)
    {
      const auto& slot = manager.m_slots[index];
      snapshot += " slot=" + std::to_string(index) + ":" +
                  std::to_string(static_cast<int>(slot.state));
      if (slot.presentation)
      {
        snapshot += "/" + std::to_string(slot.presentation->handle.generation) + ":" +
                    std::to_string(slot.presentation->identity.epoch) + ":" +
                    std::to_string(slot.presentation->identity.sequence) + ":" +
                    std::to_string(slot.presentation->identity.timelineGeneration) + ":ticket=" +
                    std::to_string(slot.presentation->workTicket
                                       ? slot.presentation->workTicket->identity.value
                                       : 0) + ":release=" +
                    std::to_string(slot.physicallyCompletedGeneration) + ":retire=" +
                    std::to_string(slot.retirementNotificationPending);
      }
    }
    return snapshot;
  }

  static std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
  NativeSubmissionFrontier(const CRenderManager& manager)
  {
    std::lock_guard lock(manager.m_presentlock);
    return manager.m_videoNativeSubmissionFrontier;
  }

  static std::optional<KODI::VIDEO::VideoPresentationPermit> SubmittedPermitFor(
      CRenderManager& manager,
      const VideoPictureIdentity& source,
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket)
  {
    std::lock_guard lock(manager.m_presentlock);
    for (const auto& [identity, record] : manager.m_videoPresentationPermits)
    {
      static_cast<void>(identity);
      if (record.permit.source == source && record.permit.workTicket == ticket &&
          record.state == KODI::VIDEO::VideoPresentationPermitState::SUBMITTED &&
          record.nativeAttempt.IsValid())
        return record.permit;
    }
    return std::nullopt;
  }

  static bool ClearNativeAttemptForTesting(
      CRenderManager& manager, const KODI::VIDEO::VideoPresentationPermit& permit)
  {
    std::lock_guard lock(manager.m_presentlock);
    const auto record = manager.m_videoPresentationPermits.find(permit.identity.value);
    if (record == manager.m_videoPresentationPermits.end() || record->second.permit != permit ||
        record->second.state != KODI::VIDEO::VideoPresentationPermitState::UNCERTAIN_SUBMISSION)
      return false;
    record->second.nativeAttempt = {};
    return true;
  }

  static bool SetNativeAttemptForTesting(
      CRenderManager& manager,
      const KODI::VIDEO::VideoPresentationPermit& permit,
      const KODI::VIDEO::VideoPresentationNativeAttemptIdentity& attempt)
  {
    std::lock_guard lock(manager.m_presentlock);
    const auto record = manager.m_videoPresentationPermits.find(permit.identity.value);
    if (record == manager.m_videoPresentationPermits.end() || record->second.permit != permit ||
        record->second.state != KODI::VIDEO::VideoPresentationPermitState::UNCERTAIN_SUBMISSION ||
        !attempt.IsValid())
      return false;
    record->second.nativeAttempt = attempt;
    return true;
  }

  static std::optional<KODI::VIDEO::CurrentOutputMailboxEvent> OutputMailboxEvent(
      CRenderManager& manager)
  {
    std::lock_guard lock(manager.m_outputAuthorityMutex);
    return manager.m_outputAuthorizationMailbox.Peek();
  }

  struct OutputAuthorityState
  {
    bool baseline{};
    bool active{};
    bool pending{};
    uint64_t activeOwner{};
    uint64_t activeOutputGeneration{};
    uint64_t activeTransitionGeneration{};
    uint64_t activeTargetGeneration{};
    uint64_t activeSurfaceGeneration{};
    uint64_t activeDrawable{};
    bool activeDrawablePhysical{};
    uint64_t pendingTransitionGeneration{};
    int pendingState{-1};
  };

  static OutputAuthorityState InspectOutputAuthorityState(CRenderManager& manager)
  {
    using namespace KODI::VIDEO;
    std::lock_guard lock(manager.m_outputAuthorityMutex);
    const auto& observer = manager.m_outputAuthority;
    const auto& coordinator = observer.Coordinator();
    OutputAuthorityState result;
    result.baseline = observer.ExistingPhysicalBaseline().has_value();
    if (const auto& active = coordinator.GetActive())
    {
      result.active = true;
      result.activeOwner = active->ownerIdentity.value;
      result.activeOutputGeneration = active->outputGeneration;
      result.activeTransitionGeneration = active->transitionGeneration;
      result.activeDrawablePhysical = active->IsDrawable();
      if (active->targetUse)
      {
        result.activeTargetGeneration = active->targetUse->targetGeneration.value;
        result.activeSurfaceGeneration = active->targetUse->targetIdentity.surface.generation;
        result.activeDrawable = active->targetUse->targetIdentity.drawable.value;
      }
    }
    if (const auto& pending = coordinator.GetPending())
    {
      result.pending = true;
      result.pendingTransitionGeneration = pending->transitionGeneration;
      result.pendingState = static_cast<int>(pending->state);
    }
    return result;
  }

  static void DrainOutputAuthorizationMailbox(CRenderManager& manager)
  {
    manager.DrainOutputAuthorizationMailbox();
  }

  static uint64_t OutputAuthorityQualificationGeneration(CRenderManager& manager)
  {
    std::lock_guard lock(manager.m_outputAuthorityMutex);
    return manager.m_outputAuthorizationMailbox.QualificationGeneration();
  }

  static bool ReplaceCurrentPreparationRequestForTesting(
      CRenderManager& manager,
      const KODI::VIDEO::VideoOutputPreparationRequest& request)
  {
    if (!request.IsValid())
      return false;
    std::lock_guard lock(manager.m_rendererLifecycleMutex);
    if (!manager.m_lastVideoOutputPreparationRequest)
      return false;
    manager.m_lastVideoOutputPreparationRequest = request;
    return true;
  }

  static std::optional<KODI::VIDEO::CandidateFrameExecutionAuthorization>
  CandidateFrameAuthorizationForTesting(const CRenderManager& manager,
                                        const RenderFrameHandle& handle)
  {
    std::lock_guard lock(manager.m_presentlock);
    if (!handle.QueueIndexValid(manager.m_QueueSize) ||
        static_cast<size_t>(handle.index) >= manager.m_slots.size())
      return std::nullopt;
    const auto frame = manager.GetSlotPresentation(handle, manager.m_slots[handle.index].state);
    return frame ? frame->candidateFrameExecutionAuthorization : std::nullopt;
  }

  static std::optional<KODI::VIDEO::VideoSemanticGeometrySnapshot>
  SemanticGeometryForTesting(const CRenderManager& manager)
  {
    return manager.GetAuthoritativeSemanticGeometry();
  }

  static void PublishPictureBoundContentRequirementForTesting(
      CRenderManager& manager,
      const KODI::WINDOWING::RuntimeContentRequirementPublication& publication)
  {
    std::scoped_lock lock(manager.m_rendererLifecycleMutex, manager.m_statelock,
                          manager.m_presentlock);
    manager.m_lastRuntimeContentRequirementPublication = publication;
    manager.m_runtimeContentRequirementPublicationGeneration =
        std::max(manager.m_runtimeContentRequirementPublicationGeneration,
                 publication.publicationGeneration);
  }

  struct VideoOutputPreparationTrace
  {
    bool frameRecord{};
    bool executionLease{};
    bool frameGraphMatches{};
    bool exactTarget{};
    bool targetStructurallyValid{};
    bool targetFactsValid{};
    uint64_t contextGeneration{};
    uint64_t targetContextGeneration{};
    uint64_t targetGeneration{};
    uint64_t imageGeneration{};
    uint64_t producerPublicationGeneration{};
    uint64_t rendererExecutionGeneration{};
    uint64_t workTicket{};
    int format{-1};
    int colorModel{-1};
    int colorPrimaries{-1};
    int colorTransfer{-1};
    int qualification{-1};
    bool referenceWhiteIsSdr{};
    bool alphaOpaque{};
  };

  static VideoOutputPreparationTrace InspectVideoOutputPreparation(
      const VulkanVideoRenderer& renderer, const RenderFrameHandle& handle)
  {
    VideoOutputPreparationTrace trace;
    const auto record = renderer.FindFrameRecord(handle);
    trace.frameRecord = record != nullptr;
    trace.executionLease = record && static_cast<bool>(record->executionLease);
    if (!record)
      return trace;
    trace.rendererExecutionGeneration = record->rendererExecutionGeneration;
    trace.workTicket = record->workTicket ? record->workTicket->identity.value : 0;

    const auto preparation = record->OutputPreparation();
    if (!preparation)
      return trace;

    auto* graph = preparation->graph;
    trace.frameGraphMatches = graph && record->GraphForExecution() == graph;
    if (!graph)
      return trace;

    trace.contextGeneration = graph->ExecutionContext().contextGeneration;
    const auto target = graph->ObserveForOutputPreparation(
        preparation->source, preparation->rendererExecutionGeneration);
    trace.exactTarget = target.has_value();
    if (!target)
      return trace;

    trace.targetStructurallyValid = target->IsStructurallyValid();
    trace.targetContextGeneration = target->key.executionContext.contextGeneration;
    trace.targetGeneration = target->key.targetGeneration;
    trace.imageGeneration = target->key.imageGeneration;
    trace.producerPublicationGeneration = target->key.publicationIdentity;
    trace.format = static_cast<int>(target->format);
    trace.colorModel = static_cast<int>(target->color.model);
    trace.colorPrimaries = static_cast<int>(target->color.primaries);
    trace.colorTransfer = static_cast<int>(target->color.transfer);
    trace.qualification = static_cast<int>(target->color.qualification);
    trace.referenceWhiteIsSdr = target->referenceWhiteIsSdr;
    trace.alphaOpaque = target->alphaOpaque;
    trace.targetFactsValid = KODI::RENDERING::VULKAN::ResolveVulkanVideoRenderTargetPreparationFacts(
                                 *target, preparation->source, graph->ExecutionContext(),
                                 preparation->encoding, preparation->outputRange)
                                 .has_value();
    return trace;
  }

  static KODI::VIDEO::PresentationTargetUseQualification InspectCurrentTargetUse(
      const CRenderManager& manager)
  {
    const auto frame = manager.GetCurrentPresentation();
    const auto participant = manager.GetPresentationTargetRealizationObservation();
    const auto target = manager.m_presentationTargetAuthority.Snapshot();
    return KODI::VIDEO::QualifyPresentationTargetUse(
        target, frame.targetUse, participant,
        manager.m_rendererExecutionGeneration);
  }

  static CRenderManager::PresentationFrame CurrentPresentationForTesting(
      const CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_presentlock);
    return manager.GetCurrentPresentation();
  }

  //! The next ordinary render of the same current frame collects producer facts again.
  static void CollectOutputPreparationProducerSnapshotsForCurrentFrame(CRenderManager& manager)
  {
    manager.CollectOutputPreparationProducerSnapshotsAfterRender(manager.GetCurrentPresentation());
  }

  static KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot ObserveCurrentOutputTarget(
      const CRenderManager& manager, const VulkanVideoRenderer& renderer)
  {
    const auto frame = manager.GetCurrentPresentation();
    return renderer.ObserveOutputPreparationRenderTarget(frame.workTicket,
                                                         frame.selectedFieldOutputOperation);
  }

  static void PrepareCurrentOutputTargetBeforePresentationAdmission(CRenderManager& manager)
  {
    manager.PrepareQualifiedOutputTargetBeforePresentationAdmission(
        manager.GetCurrentPresentation());
  }

  static int InspectPresentationStep(const CRenderManager& manager)
  {
    return static_cast<int>(manager.GetPresentationSnapshot().step);
  }

  static bool IsRenderCycleOutstanding(const CRenderManager& manager)
  {
    const auto step = manager.GetPresentationSnapshot().step;
    return step == CRenderManager::PRESENT_FRAME ||
           step == CRenderManager::PRESENT_FRAME2 ||
           step == CRenderManager::PRESENT_FLIP;
  }

  struct RenderDispatchTrace
  {
    bool rendererMatches{};
    bool rendererConfigured{};
    bool rendererGuiLayer{};
    bool currentHandleMatches{};
    bool snapshotHandleMatches{};
    bool currentHandleValid{};
    int queueSize{};
    int renderState{};
    int presentStep{};
  };

  static RenderDispatchTrace InspectRenderDispatch(const CRenderManager& manager,
                                                   const VulkanVideoRenderer& renderer,
                                                   const RenderFrameHandle& handle)
  {
    const auto snapshot = manager.GetPresentationSnapshot();
    return {manager.m_pRenderer == &renderer,
            manager.m_renderState == CRenderManager::STATE_CONFIGURED,
            manager.m_pRenderer ? manager.m_pRenderer->IsGuiLayer() : true,
            manager.m_current == handle,
            snapshot.current.handle == handle,
            handle.QueueIndexValid(manager.m_QueueSize),
            manager.m_QueueSize,
            static_cast<int>(manager.m_renderState),
            static_cast<int>(manager.m_presentstep)};
  }

  static std::optional<CRenderManager::PresentationFrame> InspectQueuedPresentation(
      CRenderManager& manager, const RenderFrameHandle& handle)
  {
    std::unique_lock lock(manager.m_presentlock);
    return manager.GetSlotPresentation(handle, CRenderManager::RenderSlotState::QUEUED);
  }

  static std::optional<CRenderManager::PresentationFrame> InspectSubmittingPresentation(
      CRenderManager& manager, const RenderFrameHandle& handle)
  {
    std::unique_lock lock(manager.m_presentlock);
    return manager.GetSlotPresentation(handle, CRenderManager::RenderSlotState::SUBMITTING);
  }

  struct CandidatePreparationTrace
  {
    bool requestPresent{};
    bool requestCurrent{};
    bool requestIntentMatches{};
    bool candidateRecordPresent{};
    uint8_t candidateComponents{};
    bool candidatePrepared{};
    bool candidateCorrelation{};
    bool activationDeferred{};
    bool authorityCommandPresent{};
    bool authorityCommandCandidate{};
    bool authorityCommandPrepared{};
    bool authorityCommandGui{};
    bool mailboxEventPresent{};
    bool mailboxEventCandidate{};
    bool mailboxCommandTransportValid{};
    bool mailboxCommandAuthorizationValid{};
    bool mailboxCommandCandidateScopeMatchesFrame{};
    bool mailboxCommandFrameIdentityMatchesAuthorization{};
    bool mailboxCommandTargetUseMatchesCandidate{};
    bool mailboxEventRequiresPlatformHandoff{};
    size_t mailboxPendingCount{};
  };

  static CandidatePreparationTrace InspectCandidatePreparation(
      const CRenderManager& manager,
      const KODI::VIDEO::VideoOutputPreparationCandidateScope& scope)
  {
    using namespace KODI::VIDEO;
    CandidatePreparationTrace trace;
    {
      std::lock_guard lock(manager.m_rendererLifecycleMutex);
      trace.requestPresent = manager.m_lastVideoOutputPreparationRequest.has_value();
      if (manager.m_lastVideoOutputPreparationRequest)
      {
        const auto& request = *manager.m_lastVideoOutputPreparationRequest;
        trace.requestCurrent = request.IsValid();
        trace.requestIntentMatches =
            request.intentGeneration == scope.intentGeneration &&
            request.sourceIdentity.epoch == scope.sourceIdentity.epoch &&
            request.sourceIdentity.sequence == scope.sourceIdentity.sequence &&
            request.sourceIdentity.timelineGeneration == scope.sourceIdentity.timelineGeneration;
      }
    }
    auto& authority = manager.m_outputPreparationAuthority;
    {
      std::lock_guard lock(authority.m_mutex);
      if (authority.m_candidate)
      {
        trace.candidateRecordPresent = authority.m_candidate->scope == scope;
        if (trace.candidateRecordPresent)
        {
          trace.candidateComponents = static_cast<uint8_t>(
              authority.m_candidate->collector.StoredComponentMask());
          trace.candidatePrepared = authority.m_candidate->prepared.has_value();
          trace.candidateCorrelation = authority.m_candidate->correlation.has_value();
        }
      }
    }
    {
      std::lock_guard lock(manager.m_outputAuthorityMutex);
      trace.activationDeferred = manager.m_outputAuthorizationMailbox.ActivationDeferred();
      trace.mailboxPendingCount = manager.m_outputAuthorizationMailbox.PendingCount();
      const auto& command = manager.m_outputAuthority.CurrentCommand();
      trace.authorityCommandPresent = command.has_value();
      if (command)
      {
        trace.authorityCommandCandidate = command->candidatePreparationScope.has_value();
        trace.authorityCommandPrepared = command->preparation.has_value();
        trace.authorityCommandGui = command->guiPreparation.has_value();
      }
      const auto event = manager.m_outputAuthorizationMailbox.Peek();
      trace.mailboxEventPresent = event.has_value();
      trace.mailboxEventCandidate = event && event->command &&
                                    event->command->candidatePreparationScope.has_value();
      trace.mailboxEventRequiresPlatformHandoff = event && event->requiresPlatformHandoff;
      if (event && event->command)
      {
        const auto& command = *event->command;
        trace.mailboxCommandTransportValid = command.IsTransportValid();
        trace.mailboxCommandAuthorizationValid = command.authorization.IsValid();
        trace.mailboxCommandCandidateScopeMatchesFrame =
            command.candidatePreparationScope && command.candidateFrameAuthorization &&
            HasSameCandidateOutputEnvironment(
                command.candidateFrameAuthorization->candidateScope,
                *command.candidatePreparationScope) &&
            command.candidateFrameAuthorization->frameIdentity.epoch ==
                command.candidatePreparationScope->sourceIdentity.epoch &&
            command.candidateFrameAuthorization->frameIdentity.timelineGeneration ==
                command.candidatePreparationScope->sourceIdentity.timelineGeneration &&
            command.candidateFrameAuthorization->candidateScope.sourceIdentity.sequence <=
                command.candidatePreparationScope->sourceIdentity.sequence;
        trace.mailboxCommandFrameIdentityMatchesAuthorization =
            command.candidateFrameAuthorization &&
            command.candidateFrameAuthorization->frameIdentity == command.authorization.identity &&
            command.candidateFrameAuthorization->frameHandle == command.authorization.handle;
        trace.mailboxCommandTargetUseMatchesCandidate =
            command.candidatePreparationScope && command.authorization.targetUse &&
            command.authorization.targetUse->targetGeneration ==
                command.candidatePreparationScope->presentationGeneration &&
            command.authorization.targetUse->targetIdentity ==
                command.candidatePreparationScope->presentationIdentity;
      }
    }
    return trace;
  }

  static bool BindRenderer(CRenderManager& manager, CBaseRenderer* renderer)
  {
    if (!manager.SetRendererForLifecycleTest(renderer, true))
      return false;
    if (renderer)
    {
      renderer->SetSemanticGeometryChangedCallback(
          [&manager](std::optional<KODI::VIDEO::VideoSemanticGeometryFacts> facts)
          { manager.ObserveSemanticGeometryFacts(facts); });
      manager.ObserveSemanticGeometryFacts(renderer->GetSemanticGeometryFacts());
    }
    return true;
  }

  static bool IsBoundRenderer(CRenderManager& manager, const CBaseRenderer* renderer)
  {
    std::lock_guard lock(manager.m_statelock);
    return manager.m_pRenderer == renderer;
  }

  static std::optional<VideoSourceLifetimeIdentity> RendererSourceLifetime(
      const VulkanVideoRenderer& renderer)
  {
    return renderer.m_sourceLifetime;
  }

  static void ConfigurePresentationPool(CRenderManager& manager, int size)
  {
    std::unique_lock lock(manager.m_presentlock);
    manager.m_acceptingPresentations = true;
    manager.m_admissionClosurePendingRevocation = false;
    manager.SetSchedulerLifecycleLocked(KODI::VIDEO::PresentationLifecycleState::RUNNING);
    manager.m_QueueSize = size;
    manager.m_current = RenderFrameHandle::ReservedPresentation();
    manager.m_past = {};
    manager.m_queued.clear();
    for (auto& slot : manager.m_slots)
      slot = {};
    for (auto& handle : manager.m_backendHandles)
      handle = {};
    for (int index = 1; index < size; ++index)
      manager.m_slots[index].state = CRenderManager::RenderSlotState::FREE;
  }

  static void ConfigureFrameSchedulerForTest(CRenderManager& manager,
                                             const VideoPicture& picture,
                                             float fps)
  {
    std::unique_lock stateLock(manager.m_statelock);
    std::unique_lock presentationLock(manager.m_presentlock);
    manager.m_picture.SetParams(picture);
    manager.m_fps = fps;
    manager.m_orientation = 0;
    manager.m_NumberBuffers = manager.m_QueueSize;
    manager.m_renderState = CRenderManager::STATE_CONFIGURED;
    manager.m_bRenderGUI = true;
    KODI::VIDEO::RendererPresentationCapabilities capabilities;
    capabilities.rendererExecutionGeneration = manager.m_rendererExecutionGeneration;
    manager.m_publishedRendererCapabilities = std::move(capabilities);
  }

  static KODI::VIDEO::VideoColorPolicySnapshots PublishPolicySnapshots(
      CRenderManager& manager, KODI::VIDEO::VideoColorPolicySnapshots snapshots)
  {
    std::optional<CRenderManager::AuthorityRevocationSnapshot> revocation;
    std::unique_lock lock(manager.m_presentlock);
    return manager.PublishColorPolicySnapshotsLocked(std::move(snapshots), revocation);
  }

  static bool ClearCompletedFrameAndDetach(CRenderManager& manager)
  {
    {
      std::unique_lock lock(manager.m_presentlock);
      manager.m_acceptingPresentations = false;
      manager.SetSchedulerLifecycleLocked(KODI::VIDEO::PresentationLifecycleState::SHUTDOWN);
      manager.m_QueueSize = 0;
      manager.m_current = {};
      manager.m_past = {};
      manager.m_queued.clear();
      manager.m_presentstep = CRenderManager::PRESENT_IDLE;
      for (auto& slot : manager.m_slots)
        slot = {};
      for (auto& handle : manager.m_backendHandles)
        handle = {};
    }
    return manager.SetRendererForLifecycleTest(nullptr, true);
  }

  static uint64_t RendererExecutionGeneration(CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_statelock);
    return manager.m_rendererExecutionGeneration;
  }

};

class CTestMonotonicPlaybackTime final
{
public:
  int64_t Now() const
  {
    if (m_deterministic.load())
      return m_hostTicks.load();
    const auto now = CurrentHostCounter();
    m_lastLiveTicks.store(now);
    return now;
  }

  std::function<int64_t()> Source()
  {
    return [this] { return Now(); };
  }

  void EnableDeterministicProgression()
  {
    // Freeze at the exact live reference sample that established the playback
    // PTS origin, not a second wall-clock reading after that sample.
    m_origin = m_lastLiveTicks.load();
    m_hostTicks.store(m_origin);
    m_deterministic.store(true);
  }

  void SetAtFrame(uint64_t frameIndex, int64_t hostFrequency)
  {
    m_hostTicks.store(ExpectedCounterAtFrame(frameIndex, hostFrequency));
  }

  void AdvanceByMediaTime(double deltaUs, int64_t hostFrequency, double playbackSpeed)
  {
    ASSERT_TRUE(m_deterministic.load());
    ASSERT_TRUE(std::isfinite(deltaUs) && deltaUs > 0.0);
    ASSERT_TRUE(hostFrequency > 0 && std::isfinite(playbackSpeed) && playbackSpeed > 0.0);
    m_hostTicks.fetch_add(static_cast<int64_t>(std::llround(
        static_cast<long double>(deltaUs) * hostFrequency / (DVD_TIME_BASE * playbackSpeed))));
  }

  int64_t ExpectedCounterAtFrame(uint64_t frameIndex, int64_t hostFrequency) const
  {
    constexpr long double numerator = 1001.0L;
    constexpr long double denominator = 60000.0L;
    const auto delta = static_cast<int64_t>(std::llround(
        static_cast<long double>(frameIndex) * numerator * hostFrequency / denominator));
    return m_origin + delta;
  }

private:
  mutable std::atomic<int64_t> m_lastLiveTicks{};
  std::atomic<int64_t> m_hostTicks{};
  std::atomic<bool> m_deterministic{};
  int64_t m_origin{};
};

inline double Rational5994Ticks(uint64_t frameIndex)
{
  constexpr uint64_t numerator = static_cast<uint64_t>(DVD_TIME_BASE) * 1001;
  constexpr uint64_t denominator = 60000;
  return static_cast<double>((frameIndex * numerator + denominator / 2) / denominator);
}

class CTestVulkanNativeRenderMsg final : public IRenderMsg
{
protected:
  void VideoParamsChange() override {}
  void GetDebugInfo(std::string&, std::string&, std::string&) override {}
  void UpdateClockSync(bool) override {}
  void UpdateRenderInfo(CRenderInfo&) override {}
  void UpdateRenderBuffers(int, int, int) override {}
  void UpdateGuiRender(bool) override {}
  void UpdateVideoRender(bool) override {}
  CVideoSettings GetVideoSettings() const override { return {}; }
};

class CTestRenderManagerOwnerLoop final : public IRenderLoop
{
public:
  CTestRenderManagerOwnerLoop(CWinSystemBase& system, CRenderManager& manager)
    : m_system{system}, m_manager{manager}
  {
    m_system.RegisterRenderLoop(this);
  }

  ~CTestRenderManagerOwnerLoop() override { m_system.UnregisterRenderLoop(this); }

  void FrameMove() override { m_manager.FrameMove(); }

  bool ProgressOwnerVideoSelection(
      const CRenderManager* manager,
      const KODI::VIDEO::VideoSelectionDeadline& observation) override
  {
    return manager == &m_manager && m_manager.ProgressOwnerVideoSelection(observation);
  }

  bool ProgressOwnerVideoSelectionAt(
      const CRenderManager* manager,
      const KODI::VIDEO::VideoSelectionDeadline& observation,
      std::chrono::steady_clock::time_point now) override
  {
    return manager == &m_manager && m_manager.ProgressOwnerVideoSelectionAt(observation, now);
  }

private:
  CWinSystemBase& m_system;
  CRenderManager& m_manager;
};

class CTestVulkanNativeRenderManagerCleanup final
{
public:
  explicit CTestVulkanNativeRenderManagerCleanup(CRenderManager& manager) : m_manager(manager) {}
  ~CTestVulkanNativeRenderManagerCleanup()
  {
    if (m_armed)
      static_cast<void>(CTestVulkanNativeTransportAccess::ClearCompletedFrameAndDetach(m_manager));
  }
  void Dismiss() noexcept { m_armed = false; }

private:
  CRenderManager& m_manager;
  bool m_armed{true};
};

namespace KODI::RENDERING::VULKAN::TEST
{
class VulkanSdrWaylandPresentationCoordinatorTestAccess final
{
public:
  static VulkanSdrPresentationBlocker ValidateRequest(
      const VulkanSdrWaylandPresentationCoordinator& coordinator,
      const VulkanSdrWaylandPresentationRequest& request)
  {
    auto blocker = VulkanSdrPresentationBlocker::NONE;
    static_cast<void>(coordinator.ValidateRequest(request, blocker));
    return blocker;
  }
};

class VulkanRuntimeBundleTestAccess final
{
public:
  static VulkanRuntimeFrameInput ObserveSelectedFrameInputForTesting(const VulkanRuntimeBundle& bundle)
  {
    auto input = bundle.MakeRuntimeFrameInput();
    input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
    return input;
  }
  static bool BeginQuiesceForPhysicalReplacement(
      VulkanRuntimeBundle& bundle,
      const KODI::VIDEO::PhysicalActivationRuntimeIdentity& predecessorRuntime,
      const KODI::VIDEO::PresentationTargetUseCorrelation& predecessorTarget) noexcept
  {
    return bundle.BeginQuiesceForPhysicalReplacement(predecessorRuntime, predecessorTarget);
  }

  static int GuiInitialContentLastWait(const VulkanRuntimeBundle& bundle) noexcept
  {
    return bundle.m_guiInitialContentLastWait;
  }

  static bool CandidateFirstVideoOutputRetained(const VulkanRuntimeBundle& bundle) noexcept
  {
    return bundle.m_candidateFirstVideoOutputRetained;
  }

  static bool CandidateFirstVideoFramePresent(const VulkanRuntimeBundle& bundle) noexcept
  {
    return bundle.m_candidateFirstVideoFrame.has_value();
  }

  static std::optional<::VideoPictureIdentity> CandidateFirstVideoFrameIdentity(
      const VulkanRuntimeBundle& bundle) noexcept
  {
    return bundle.m_candidateFirstVideoFrame
               ? std::optional<::VideoPictureIdentity>{bundle.m_candidateFirstVideoFrame->source}
               : std::nullopt;
  }

  static bool CandidateSdrOutputPinValid(const VulkanRuntimeBundle& bundle) noexcept
  {
    return bundle.m_candidateFirstVideoSdrOutputReadLease &&
           bundle.m_candidateFirstVideoSdrOutputReadLease->IsValid();
  }

  static bool NativeSdrOutputGraphPresent(const VulkanRuntimeBundle& bundle) noexcept
  {
    return bundle.m_native.output != nullptr;
  }

  static void SetPresentationTargetIdentityForTest(
      VulkanRuntimeBundle& bundle,
      KODI::VIDEO::PresentationTargetIdentity identity)
  {
    bundle.m_presentationTargetIdentity = std::move(identity);
  }

  static void SetRealizationKeyForTest(VulkanRuntimeBundle& bundle,
                                       VulkanRuntimeRealizationKey key)
  {
    bundle.m_realizationKey = std::move(key);
  }

  static void SetNativeSdrPreparationIdentityForTest(
      VulkanRuntimeBundle& bundle,
      VulkanNativeSdrVideoPreparationIdentity identity)
  {
    if (bundle.m_outputTransform.nativeSdrVideoPreparation)
      bundle.m_outputTransform.nativeSdrVideoPreparation = std::move(identity);
  }

  static void SetOutputPreparedForTest(VulkanRuntimeBundle& bundle, bool prepared)
  {
    bundle.m_outputPrepared = prepared;
  }

  static void SetPendingPresentationGenerationForTest(VulkanRuntimeBundle& bundle,
                                                       uint64_t generation)
  {
    bundle.m_pendingPresentationGeneration = generation;
  }

  static void SetOutputPolicyForTest(VulkanRuntimeBundle& bundle,
                                     VulkanNativeOutputPolicySnapshot policy)
  {
    bundle.m_outputPolicy = std::move(policy);
  }

  static uint16_t GuiOnlyPqCompositionAdmissionBlocker(const VulkanRuntimeBundle& bundle,
                                                       uint64_t presentationGeneration,
                                                       const KODI::VIDEO::PresentationTargetIdentity& target,
                                                       const VulkanOutputTargetHandle& handle,
                                                       uint64_t publicationGeneration)
  {
    const auto* const presentedOutput =
        bundle.m_native.pqPresentation ? bundle.m_native.pqPresentation->SubmittedOutput() : nullptr;
    if (bundle.m_state != VulkanRuntimeState::ACTIVE || !bundle.IsActive())
      return 1;
    if (bundle.m_videoFrameExpected || !bundle.m_frameCoordinator ||
        bundle.m_frameCoordinator->LastAcceptedCompositionMode() != VulkanCompositionMode::GUI_ONLY)
      return 2;
    if (!bundle.m_native.gui || !bundle.m_native.pqOutput || !bundle.m_native.pqPresentation ||
        !bundle.m_native.wayland)
      return 3;
    if (target != bundle.m_presentationTargetIdentity ||
        presentationGeneration != bundle.m_pendingPresentationGeneration ||
        !bundle.m_native.wayland->Target().IsReady() ||
        bundle.m_native.wayland->Target().Identity().presentationGeneration != presentationGeneration ||
        bundle.m_native.wayland->Target().Identity().surface != target.surface ||
        bundle.m_native.wayland->Target().Identity().drawable != target.drawable)
      return 4;
    if (!presentedOutput || !presentedOutput->IsValid() || presentedOutput->videoSourceIdentity ||
        presentedOutput->workTicket || presentedOutput->candidate != bundle.m_ownerInstanceIdentity ||
        presentedOutput->runtimeGeneration != bundle.m_generation ||
        presentedOutput->executionContext != bundle.m_native.pqOutput->ExecutionContext() ||
        presentedOutput->view.handle != handle ||
        presentedOutput->publicationGeneration != publicationGeneration)
      return 5;
    if (bundle.m_native.pqOutput->Publication().HasCurrent())
      return 6;
    if (bundle.m_frameCoordinator->State() != VulkanRuntimeFrameCoordinatorStatus::COMPLETE)
      return 7;
    if (!bundle.m_native.gui->Frame().HasDefinedContent())
      return 8;
    if (!bundle.m_outputTransform.IsValid() || bundle.m_outputTransformGeneration == 0 ||
        bundle.m_realizationGeneration == 0)
      return 9;
    if (!bundle.m_native.pqOutput->CanAcceptComposition())
      return 10;
    return 0;
  }

  static void SetOutputTransformForTest(VulkanRuntimeBundle& bundle,
                                        VulkanOutputTransformContract outputTransform,
                                        uint64_t transformGeneration,
                                        uint64_t realizationGeneration)
  {
    bundle.m_outputTransform = std::move(outputTransform);
    bundle.m_outputTransformGeneration = transformGeneration;
    bundle.m_realizationGeneration = realizationGeneration;
  }

  static bool ProgressShutdownDrain(VulkanRuntimeBundle& bundle, uint64_t opportunity)
  {
    return bundle.ProgressNativeFrameWork(VulkanRuntimeBundle::NativeFrameProgressMode::DRAIN,
                                          VulkanNativeProgressOrigin::QUIESCE_DRAIN,
                                          opportunity);
  }

  static VulkanRuntimeFrameCoordinatorStatus ProgressGuiOnlyCompositionAfterPqTake(
      VulkanRuntimeBundle& bundle,
      const VulkanOutputTargetHandle& handle,
      uint64_t publicationGeneration,
      uint64_t presentationGeneration,
      const KODI::VIDEO::PresentationTargetIdentity& target,
      uint64_t opportunity)
  {
    return bundle.ProgressGuiOnlyCompositionAfterPqTake(
        handle, publicationGeneration, presentationGeneration, target, opportunity);
  }

  static const VulkanRuntimeBundle::VideoGuiCompositionDiagnosticState&
  LastVideoGuiCompositionDiagnostic(const VulkanRuntimeBundle& bundle)
  {
    return bundle.m_lastVideoGuiCompositionDiagnostic;
  }

  static bool ObsoleteCompletionDrained(const VulkanRuntimeBundle& bundle)
  {
    return bundle.m_obsoleteCompletionDrainedLogged;
  }

  static bool ObsoleteCompositionSuppressed(const VulkanRuntimeBundle& bundle)
  {
    return bundle.m_obsoleteCompositionSuppressedLogged;
  }

  static bool ObsoleteGuiContentReleased(const VulkanRuntimeBundle& bundle)
  {
    return bundle.m_obsoleteGuiContentReleased;
  }

  static bool UnsubmittedPresentationRevoked(const VulkanRuntimeBundle& bundle)
  {
    return bundle.m_unsubmittedPresentationRevoked;
  }

  static const std::optional<VulkanRuntimeFrameInput::VideoFrame>& PresentedVideoFrame(
      const VulkanRuntimeBundle& bundle)
  {
    return bundle.m_presentedVideoFrame;
  }

  static bool PresentedVideoFrameExpected(const VulkanRuntimeBundle& bundle)
  {
    return bundle.m_videoFrameExpected;
  }

  static const std::optional<KODI::VIDEO::VideoPresentationOutputDisposition>&
  VideoPresentationOutputDisposition(const VulkanRuntimeBundle& bundle)
  {
    return bundle.m_videoPresentationOutputDisposition;
  }

  static std::optional<VideoPictureIdentity> PresentedVideoFrameSource(
      const VulkanRuntimeBundle& bundle)
  {
    if (!bundle.m_presentedVideoFrame)
      return std::nullopt;
    return bundle.m_presentedVideoFrame->source;
  }

  static void SetCandidateImageDescription(
      VulkanRuntimeBundle& bundle,
      std::shared_ptr<KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner> owner)
  {
    bundle.m_candidateImageDescription = std::move(owner);
  }

  static void ProgressDrain(VulkanRuntimeBundle& bundle) noexcept
  {
    static_cast<void>(
        bundle.ProgressNativeFrame(VulkanRuntimeBundle::NativeFrameProgressMode::DRAIN));
  }

  static bool SimulateActiveWithInjectedPqTarget(VulkanRuntimeBundle& bundle) noexcept
  {
    if (!bundle.m_nativeReady || bundle.m_state != VulkanRuntimeState::PREPARING ||
        !bundle.m_outputPrepared || !bundle.m_pqOutputContract || !bundle.m_native.pqOutput ||
        !bundle.m_native.pqPresentation || !bundle.m_native.wayland ||
        !bundle.m_native.wayland->Target().IsReady() || bundle.m_native.output ||
        bundle.m_native.presentation ||
        bundle.m_native.pqOutput->CandidateIdentity() != bundle.m_ownerInstanceIdentity ||
        bundle.m_native.pqOutput->RuntimeGeneration() != bundle.m_generation)
      return false;

    // This test-only transition models publication of a fully prepared candidate. Production
    // activation remains owned by the generation controller and is deliberately not bypassed.
    bundle.m_state = VulkanRuntimeState::ACTIVE;
    return true;
  }
};
} // namespace KODI::RENDERING::VULKAN::TEST

namespace
{
VKAPI_ATTR VkResult VKAPI_CALL PackedTenBitPqSurfaceFormats(
    VkPhysicalDevice, VkSurfaceKHR, uint32_t* count, VkSurfaceFormatKHR* formats)
{
  if (!formats)
  {
    *count = 1;
    return VK_SUCCESS;
  }
  formats[0] = {VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                VK_COLOR_SPACE_PASS_THROUGH_EXT};
  *count = 1;
  return VK_SUCCESS;
}

[[maybe_unused]] VKAPI_ATTR VkResult VKAPI_CALL PqAndSdrPassThroughSurfaceFormats(
    VkPhysicalDevice, VkSurfaceKHR, uint32_t* count, VkSurfaceFormatKHR* formats)
{
  if (!formats)
  {
    *count = 2;
    return VK_SUCCESS;
  }
  formats[0] = {VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                VK_COLOR_SPACE_PASS_THROUGH_EXT};
  formats[1] = {VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_PASS_THROUGH_EXT};
  *count = 2;
  return VK_SUCCESS;
}

[[maybe_unused]] VKAPI_ATTR VkResult VKAPI_CALL PqOnlyPassThroughSurfaceFormats(
    VkPhysicalDevice, VkSurfaceKHR, uint32_t* count, VkSurfaceFormatKHR* formats)
{
  if (!formats)
  {
    *count = 1;
    return VK_SUCCESS;
  }
  formats[0] = {VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                VK_COLOR_SPACE_PASS_THROUGH_EXT};
  *count = 1;
  return VK_SUCCESS;
}

struct VideoGraphAttachState
{
  pl_log_t log{};
  pl_vulkan_t vulkan{};
  pl_gpu_t gpu{};
  pl_fmt_t targetFormats[4]{};
  pl_tex_t targetTextures[4]{};
  uintptr_t rendererToken{0x990};
  VkSemaphore renderSemaphore{reinterpret_cast<VkSemaphore>(0x991)};
  unsigned int wrappedTargets{};
  unsigned int imports{};
  unsigned int destroys{};
  unsigned int renderCalls{};
  unsigned int rgbContainmentCalls{};
  unsigned int outputContainmentCalls{};
  std::function<void()> onRender;
};

VideoGraphAttachState* g_videoGraphAttachState{};

class ScopedVideoGraphAttachState final
{
public:
  ScopedVideoGraphAttachState() : m_previous(g_videoGraphAttachState)
  {
    g_videoGraphAttachState = &m_state;
  }
  ~ScopedVideoGraphAttachState() { g_videoGraphAttachState = m_previous; }

  ScopedVideoGraphAttachState(const ScopedVideoGraphAttachState&) = delete;
  ScopedVideoGraphAttachState& operator=(const ScopedVideoGraphAttachState&) = delete;

private:
  VideoGraphAttachState* const m_previous;
  VideoGraphAttachState m_state;
};

pl_log AttachCreateLog(int, const pl_log_params*)
{
  return &g_videoGraphAttachState->log;
}

void AttachDestroyLog(pl_log*) {}

pl_vulkan AttachImportVulkan(pl_log, const pl_vulkan_import_params*)
{
  ++g_videoGraphAttachState->imports;
  g_videoGraphAttachState->vulkan.gpu = &g_videoGraphAttachState->gpu;
  return &g_videoGraphAttachState->vulkan;
}

void AttachDestroyVulkan(pl_vulkan*) { ++g_videoGraphAttachState->destroys; }

pl_tex AttachWrapTarget(pl_gpu, const pl_vulkan_wrap_params* params)
{
  if (!g_videoGraphAttachState || !params || g_videoGraphAttachState->wrappedTargets >= 4)
    return nullptr;
  const auto index = g_videoGraphAttachState->wrappedTargets++;
  auto& format = g_videoGraphAttachState->targetFormats[index];
  format = {};
  format.type = PL_FMT_FLOAT;
  format.num_components = 4;
  format.num_planes = 0;
  format.component_depth[0] = 16;
  format.component_depth[1] = 16;
  format.component_depth[2] = 16;
  format.component_depth[3] = 16;
  format.sample_order[0] = 0;
  format.sample_order[1] = 1;
  format.sample_order[2] = 2;
  format.sample_order[3] = 3;
  format.opaque = false;
  format.caps = static_cast<pl_fmt_caps>(PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_SAMPLEABLE);
  auto& texture = g_videoGraphAttachState->targetTextures[index];
  texture.params.w = params->width;
  texture.params.h = params->height;
  texture.params.format = &format;
  texture.params.renderable = true;
  texture.params.sampleable = true;
  return &texture;
}

void AttachDestroyTargetTexture(pl_gpu, pl_tex* texture)
{
  if (texture)
    *texture = nullptr;
}

void AttachReleaseTarget(pl_gpu, const pl_vulkan_release_params*) {}

bool AttachHoldTarget(pl_gpu, const pl_vulkan_hold_params* params)
{
  if (!params || !params->out_layout)
    return false;
  *params->out_layout = VK_IMAGE_LAYOUT_GENERAL;
  return true;
}

pl_renderer AttachCreateRenderer(pl_log, pl_gpu)
{
  return reinterpret_cast<pl_renderer>(&g_videoGraphAttachState->rendererToken);
}

void AttachDestroyRenderer(pl_renderer* renderer)
{
  if (renderer)
    *renderer = nullptr;
}

bool AttachRender(pl_renderer, const pl_frame*, const pl_frame*, const pl_render_params* params)
{
  ++g_videoGraphAttachState->renderCalls;
  if (g_videoGraphAttachState->onRender)
    g_videoGraphAttachState->onRender();
  if (!params || !params->hooks)
    return params && params->num_hooks == 0;

  pl_shader_params shaderParameters{};
  shaderParameters.glsl.version = 450;
  pl_shader shader = pl_shader_alloc(nullptr, &shaderParameters);
  if (!shader)
    return false;

  bool success = true;
  for (int index = 0; index < params->num_hooks; ++index)
  {
    const pl_hook* hook = params->hooks[index];
    if (!hook || !hook->hook)
    {
      success = false;
      break;
    }
    if (hook->reset)
      hook->reset(hook->priv);
    for (const int stage : {PL_HOOK_RGB, PL_HOOK_OUTPUT})
    {
      if (!(hook->stages & stage))
        continue;
      pl_hook_params hookParams{};
      hookParams.stage = static_cast<pl_hook_stage>(stage);
      hookParams.sh = shader;
      const auto result = hook->hook(hook->priv, &hookParams);
      if (result.failed)
        success = false;
      else if (stage == PL_HOOK_RGB)
        ++g_videoGraphAttachState->rgbContainmentCalls;
      else
        ++g_videoGraphAttachState->outputContainmentCalls;
    }
  }
  pl_shader_free(&shader);
  return success;
}

void AttachFlush(pl_gpu)
{
}

VkSemaphore AttachCreateSemaphore(pl_gpu, const pl_vulkan_sem_params*)
{
  return g_videoGraphAttachState->renderSemaphore;
}

void AttachDestroySemaphore(pl_gpu, VkSemaphore* semaphore)
{
  if (semaphore)
    *semaphore = VK_NULL_HANDLE;
}

class Hdr10TestSourceImporter final : public KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter
{
public:
  KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind Kind() const override
  {
    return KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind::SOFTWARE;
  }

  KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportAdmission CanImport(
      const KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportRequest& request) const override
  {
    return request.IsStructurallyValid()
               ? KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportAdmission::ACCEPTED
               : KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportAdmission::INVALID_REQUEST;
  }

  KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportResult Import(
      const KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportRequest& request) override
  {
    using namespace KODI::VIDEO;
    using namespace KODI::VIDEO::LIBPLACEBO;
    const auto decoded = DescribeDecodedImage(request.picture->sourceColorState.layout);
    const auto layout = decoded ? DescribeLibplaceboImportedResourceLayout(*decoded) : std::nullopt;
    if (!layout)
      return {LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt};

    std::vector<LibplaceboImportedImageDescriptor> images;
    for (const auto& plane : layout->planes)
      images.push_back({plane.planeIndex, plane.width, plane.height});
    LibplaceboImportedResourceBundle imported{
        request.resource,
        request.expectedExecutionContext,
        Kind(),
        std::move(images),
        LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED,
        *layout};
    for (std::size_t index = 0; index < imported.images.size(); ++index)
    {
      auto& plane = imported.planes.emplace_back();
      plane.descriptor = imported.images[index];
      plane.texture = reinterpret_cast<pl_tex>(0xA00 + index);
      plane.plane.texture = plane.texture;
      const auto& planeLayout = layout->planes[index];
      plane.plane.components = planeLayout.componentCount;
      for (uint8_t component = 0; component < planeLayout.componentCount; ++component)
        plane.plane.component_mapping[component] = planeLayout.componentMapping[component];
    }
    return {LibplaceboOperationStatus::SUCCESS, std::move(imported)};
  }

  KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus Retire(
      KODI::VIDEO::LIBPLACEBO::LibplaceboImportedResourceBundle& imported,
      const KODI::VIDEO::LIBPLACEBO::LibplaceboBackendSnapshot&) override
  {
    imported.planes.clear();
    imported.images.clear();
    return KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS;
  }
};

VulkanLibplaceboProducerBundleRequest VideoGraphAttachRequest()
{
  VulkanLibplaceboProducerBundleRequest request;
  request.backendApi = {AttachCreateLog, AttachDestroyLog, AttachImportVulkan,
                        AttachDestroyVulkan};
  request.targetApi = {TEST::ImageApi(), AttachWrapTarget, AttachDestroyTargetTexture,
                       AttachReleaseTarget, AttachHoldTarget};
  request.rendererApi = {AttachCreateRenderer, AttachDestroyRenderer, AttachRender, nullptr};
  request.completionProviderApi = {AttachFlush};
  request.executionApi = {AttachFlush, AttachCreateSemaphore, AttachDestroySemaphore};
  return request;
}

[[maybe_unused]] bool PublishVideoTarget(VulkanRuntimeVideoGraph& graph,
                        VulkanRuntimeFoundation& foundation,
                        const VideoPictureIdentity& source,
                        uint64_t workGeneration,
                        std::size_t slotIndex,
                        KODI::VIDEO::GuiCompositionColorDomain color = {
                            KODI::VIDEO::GuiColorModel::RGB,
                            KODI::VIDEO::GuiColorPrimaries::BT709,
                            KODI::VIDEO::GuiColorTransfer::LINEAR,
                            KODI::VIDEO::GuiColorDomainQualification::QUALIFIED},
                        float maximumLinearComponent = 1.0F,
                        float referenceWhiteNits = 203.0F,
                        std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket =
                            std::nullopt,
                        bool knownSignalEnvelope = true,
                        std::optional<bool> qualifiedRpuRenderInputAttached = std::nullopt)
{
  auto& producer = KODI::RENDERING::VULKAN::TEST::VulkanRuntimeVideoGraphTestAccess::Producer(graph);
  const auto context = graph.ExecutionContext();
  const KODI::VIDEO::LIBPLACEBO::RendererSlotHandle slot{slotIndex, workGeneration};
  const KODI::VIDEO::LIBPLACEBO::PresentationResourceLease resource =
      KODI::VIDEO::LIBPLACEBO::PresentationResourceLease::Primary(
          RenderFrameHandle{static_cast<int>(slotIndex), workGeneration});
  const KODI::VIDEO::LIBPLACEBO::RendererWorkIdentity work{slot, resource, workGeneration, {}};
  const auto backend = producer.Backend().Snapshot();
  auto reservation = producer.TargetPool().Reserve(
      slot, source, {}, [&]() {
        auto target = producer.TargetRealizer().Create(
            backend, {context, 64, 36,
                     KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetFormat::FLOAT_RGBA_16});
        return target.status == KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetStatus::SUCCESS
                   ? std::move(target.target)
                   : nullptr;
      });
  if (!reservation.IsAccepted() || !producer.TargetPool().Commit(reservation, work) ||
      !reservation.target)
    return false;

  auto& target = *reservation.target;
  const KODI::VIDEO::LIBPLACEBO::RenderTargetContentIdentity content{
      target.Descriptor().identity, work, workGeneration};
  using KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetStatus;
  if (target.ReserveContent(content, source, context) != LibplaceboRenderTargetStatus::SUCCESS ||
      target.CommitContent(content, context) != LibplaceboRenderTargetStatus::SUCCESS ||
      target.RegisterWork(work, content, source, context) != LibplaceboRenderTargetStatus::SUCCESS ||
      target.MarkContentSubmission(content, true, context) != LibplaceboRenderTargetStatus::SUCCESS ||
      target.ReconcileWork({context, work,
                            KODI::VIDEO::LIBPLACEBO::RendererCompletionState::COMPLETE}) !=
          LibplaceboRenderTargetStatus::SUCCESS)
    return false;

  auto* physical = GetVulkanLibplaceboRenderTargetPhysicalResource(target);
  if (!physical ||
      !physical->ReleaseToLibplacebo(context, target.Descriptor().identity.targetGeneration,
                                     physical->ImageGeneration()))
    return false;
  VkImageLayout layout{};
  if (!physical->HoldFromLibplacebo(context, target.Descriptor().identity.targetGeneration,
                                    physical->ImageGeneration(),
                                    reinterpret_cast<VkSemaphore>(0x777), workGeneration, layout))
    return false;
  physical->MarkCompletion();

  VulkanCompletionToken producerCompletion;
  if (foundation.Completion().IssueMarker(producerCompletion) !=
      VulkanCompletionIssueStatus::SUCCESS)
    return false;
  auto& nativeState = *TEST::g_nativeGraphState;
  nativeState.completedValue = std::max(nativeState.completedValue,
                                        nativeState.lastTimelineSignalValue);
  const auto targetGeneration = target.Descriptor().identity.targetGeneration;
  const VulkanCompletedVideoTargetCandidate candidate{
      source,
      work,
      content,
      context,
      targetGeneration,
      physical->ImageGeneration(),
      producerCompletion,
      color,
      true,
      true,
      knownSignalEnvelope
          ? KODI::VIDEO::LinearSignalEnvelope::Proven(
                color, 0.0F, maximumLinearComponent, referenceWhiteNits,
                KODI::VIDEO::LinearSignalEnvelopeProvenance::PROVEN_BY_PRODUCER_CONTRACT,
                targetGeneration)
          : KODI::VIDEO::LinearSignalEnvelope::Unknown(color, targetGeneration),
      knownSignalEnvelope
          ? KODI::VIDEO::LinearSignalEnvelopePolicyIdentity{
                KODI::VIDEO::LinearSignalEnvelopePolicyKind::SDR_DIRECT_RGB_ONE_TO_ONE,
                workGeneration, workGeneration}
          : KODI::VIDEO::LinearSignalEnvelopePolicyIdentity{},
      std::move(workTicket), qualifiedRpuRenderInputAttached};
  return producer.Publication().Publish(
             producer.TargetPool(), target, candidate,
             VideoSourceLifetimeIdentity::FromPicture(source)) ==
         VulkanCompletedVideoTargetPublicationStatus::SUCCESS;
}

bool SubmitEmptyGuiFrame(VulkanRuntimeBundle& bundle)
{
  auto& frame = bundle.GuiGraph()->Frame();
  return frame.BeginFrame() == VulkanGuiFrameStatus::SUCCESS &&
         frame.EndFrame() == VulkanGuiFrameStatus::SUCCESS;
}


void CompleteTimeline(TEST::NativeGraphState& state)
{
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
}

// End an isolated fake device's lifetime only after all case-specific assertions.
// Prefer normal exact completion and retirement; terminal device authority is
// a final-shutdown fallback, never permission to reuse an unresolved resource.
[[maybe_unused]] void FinalizeIsolatedMockRuntime(VulkanRuntimeBundle& bundle,
                                     TEST::NativeGraphState& state)
{
  bundle.AuthorizeFinalShutdownGuiRetirement();
  ASSERT_TRUE(bundle.BeginQuiesce());

  // The fixture supplies exact fake release fences rather than assuming device
  // idle proves the compositor has finished with a swapchain image.
  if (state.queuePresentResult != VK_ERROR_DEVICE_LOST && DrainBundle(bundle, state))
  {
    ASSERT_TRUE(bundle.BeginRetire());
    ASSERT_TRUE(bundle.FinishRetire());
    return;
  }
  if (state.queuePresentResult == VK_ERROR_DEVICE_LOST)
    state.waitDeviceIdleResult = VK_ERROR_DEVICE_LOST;

  auto* foundation = bundle.Foundation();
  ASSERT_NE(foundation, nullptr);
  auto attempt = foundation->Device().EstablishTerminalTeardownAuthority();
  ASSERT_EQ(attempt.status, VulkanDeviceTerminalTeardownStatus::AUTHORIZED);
  ASSERT_TRUE(attempt.authority);
  ASSERT_TRUE(bundle.FinalizeForTerminalShutdown(*attempt.authority));
  ASSERT_TRUE(foundation->ConsumeTerminalTeardownAuthority(*attempt.authority));
}

[[maybe_unused]] void RenderFrame(CRenderManager& renderManager, bool clear)
{
  renderManager.Render(true, 0, 255, clear);
}

[[maybe_unused]] ::testing::AssertionResult SubmitAndPollEmptyGuiFrame(
    VulkanRuntimeBundle& bundle,
    TEST::NativeGraphState& state)
{
  if (!SubmitEmptyGuiFrame(bundle))
    return ::testing::AssertionFailure() << "empty GUI frame begin/end failed";
  CompleteTimeline(state);
  if (!bundle.GuiGraph())
    return ::testing::AssertionFailure() << "GUI graph is unavailable after frame submission";
  const auto status = bundle.GuiGraph()->Frame().Poll();
  if (status != VulkanGuiConsumerStatus::RECORDED)
    return ::testing::AssertionFailure() << "GUI frame poll returned status="
                                         << static_cast<int>(status);
  return ::testing::AssertionSuccess();
}

class NativeRuntimeGuiTexture final : public CTexture
{
public:
  explicit NativeRuntimeGuiTexture(uint8_t seed) : CTexture(2, 2, XB_FMT_RGBA8)
  {
    std::array<uint8_t, 16> pixels{};
    for (std::size_t i = 0; i < pixels.size(); i += 4)
    {
      pixels[i] = seed;
      pixels[i + 1] = static_cast<uint8_t>(seed ^ 0x5a);
      pixels[i + 2] = static_cast<uint8_t>(seed ^ 0xa5);
      pixels[i + 3] = 0xff;
    }
    Update(2, 2, 8, XB_FMT_RGBA8, pixels.data(), false);
    SetScalingMethod(TEXTURE_SCALING::UNKNOWN);
  }

  void CreateTextureObject() override {}
  void DestroyTextureObject() override {}
  void LoadToGPU() override {}
  void BindToUnit(unsigned int) override {}
};

std::array<uint8_t, 2 * 1024 * 1024> g_nativeGuiTextureUploadMemory{};

VkResult VKAPI_PTR NativeGuiTextureImageFormat(VkPhysicalDevice, VkFormat, VkImageType,
                                               VkImageTiling, VkImageUsageFlags,
                                               VkImageCreateFlags,
                                               VkImageFormatProperties* properties)
{
  *properties = {{4096, 4096, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, 0};
  return VK_SUCCESS;
}

void VKAPI_PTR NativeGuiTextureMemoryProperties(VkPhysicalDevice,
                                                VkPhysicalDeviceMemoryProperties* properties)
{
  *properties = {};
  properties->memoryTypeCount = 2;
  properties->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
  properties->memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                             VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
}

VkResult VKAPI_PTR NativeGuiTextureCreateBuffer(VkDevice, const VkBufferCreateInfo*,
                                                const VkAllocationCallbacks*, VkBuffer* buffer)
{
  *buffer = TEST::Opaque<VkBuffer>(0x7a01);
  return VK_SUCCESS;
}

void VKAPI_PTR NativeGuiTextureDestroyBuffer(VkDevice, VkBuffer,
                                             const VkAllocationCallbacks*)
{
}

void VKAPI_PTR NativeGuiTextureBufferRequirements(VkDevice, VkBuffer,
                                                  VkMemoryRequirements* requirements)
{
  *requirements = {2 * 1024 * 1024, 256, 0x2};
}

VkResult VKAPI_PTR NativeGuiTextureAllocateStaging(VkDevice, const VkMemoryAllocateInfo* info,
                                                   const VkAllocationCallbacks*,
                                                   VkDeviceMemory* memory)
{
  if (info->memoryTypeIndex != 1)
    return VK_ERROR_FEATURE_NOT_PRESENT;
  *memory = TEST::Opaque<VkDeviceMemory>(0x7a02);
  return VK_SUCCESS;
}

void VKAPI_PTR NativeGuiTextureFreeStaging(VkDevice, VkDeviceMemory,
                                           const VkAllocationCallbacks*)
{
}

VkResult VKAPI_PTR NativeGuiTextureBindBuffer(VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize)
{
  return VK_SUCCESS;
}

VkResult VKAPI_PTR NativeGuiTextureMap(VkDevice, VkDeviceMemory, VkDeviceSize offset,
                                       VkDeviceSize size, VkMemoryMapFlags, void** data)
{
  if (offset > g_nativeGuiTextureUploadMemory.size() ||
      size > g_nativeGuiTextureUploadMemory.size() - offset)
    return VK_ERROR_MEMORY_MAP_FAILED;
  *data = g_nativeGuiTextureUploadMemory.data() + offset;
  return VK_SUCCESS;
}

VkResult VKAPI_PTR NativeGuiTextureFlush(VkDevice, uint32_t, const VkMappedMemoryRange*)
{
  return VK_SUCCESS;
}

void VKAPI_PTR NativeGuiTextureUnmap(VkDevice, VkDeviceMemory)
{
}

void VKAPI_PTR NativeGuiTextureCopy(VkCommandBuffer, VkBuffer, VkImage, VkImageLayout layout,
                                    uint32_t regionCount, const VkBufferImageCopy*)
{
  EXPECT_EQ(layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  EXPECT_EQ(regionCount, 1U);
  TEST::g_state->events.emplace_back("GuiTextureUploadCopy");
}

void VKAPI_PTR NativeGuiTextureBarrier(VkCommandBuffer, VkPipelineStageFlags,
                                       VkPipelineStageFlags, VkDependencyFlags, uint32_t,
                                       const VkMemoryBarrier*, uint32_t,
                                       const VkBufferMemoryBarrier*, uint32_t,
                                       const VkImageMemoryBarrier* barrier)
{
  ASSERT_NE(barrier, nullptr);
  TEST::g_state->events.emplace_back("GuiTextureUploadBarrier");
}

[[maybe_unused]] VulkanGuiTextureUploadNativeApi NativeGuiTextureUploadApi()
{
  VulkanGuiTextureUploadNativeApi api;
  api.image = TEST::ImageApi();
  api.image.getImageFormatProperties = NativeGuiTextureImageFormat;
  api.image.getMemoryProperties = NativeGuiTextureMemoryProperties;
  api.createBuffer = NativeGuiTextureCreateBuffer;
  api.destroyBuffer = NativeGuiTextureDestroyBuffer;
  api.getBufferMemoryRequirements = NativeGuiTextureBufferRequirements;
  api.allocateMemory = NativeGuiTextureAllocateStaging;
  api.freeMemory = NativeGuiTextureFreeStaging;
  api.bindBufferMemory = NativeGuiTextureBindBuffer;
  api.mapMemory = NativeGuiTextureMap;
  api.flushMappedMemoryRanges = NativeGuiTextureFlush;
  api.unmapMemory = NativeGuiTextureUnmap;
  api.cmdCopyBufferToImage = NativeGuiTextureCopy;
  api.cmdPipelineBarrier = NativeGuiTextureBarrier;
  return api;
}

VulkanGuiGeometryNativeApi NativeGuiGeometryApi()
{
  VulkanGuiGeometryNativeApi api;
  api.getMemoryProperties = NativeGuiTextureMemoryProperties;
  api.createBuffer = NativeGuiTextureCreateBuffer;
  api.destroyBuffer = NativeGuiTextureDestroyBuffer;
  api.getBufferMemoryRequirements = NativeGuiTextureBufferRequirements;
  api.allocateMemory = NativeGuiTextureAllocateStaging;
  api.freeMemory = NativeGuiTextureFreeStaging;
  api.bindBufferMemory = NativeGuiTextureBindBuffer;
  api.mapMemory = NativeGuiTextureMap;
  api.unmapMemory = NativeGuiTextureUnmap;
  api.flushMappedMemoryRanges = NativeGuiTextureFlush;
  api.getPhysicalDeviceProperties = [](VkPhysicalDevice, VkPhysicalDeviceProperties*) {};
  return api;
}

void VKAPI_PTR NativeGuiDrawBindPipeline(VkCommandBuffer, VkPipelineBindPoint, VkPipeline)
{
}

void VKAPI_PTR NativeGuiDrawSetViewport(VkCommandBuffer, uint32_t, uint32_t,
                                        const VkViewport*)
{
}

void VKAPI_PTR NativeGuiDrawSetScissor(VkCommandBuffer, uint32_t, uint32_t,
                                       const VkRect2D*)
{
}

void VKAPI_PTR NativeGuiDrawBindVertexBuffers(VkCommandBuffer, uint32_t, uint32_t,
                                              const VkBuffer*, const VkDeviceSize*)
{
}

void VKAPI_PTR NativeGuiDrawBindIndexBuffer(VkCommandBuffer, VkBuffer, VkDeviceSize,
                                            VkIndexType)
{
}

void VKAPI_PTR NativeGuiDrawBindDescriptorSets(VkCommandBuffer, VkPipelineBindPoint,
                                               VkPipelineLayout, uint32_t, uint32_t,
                                               const VkDescriptorSet*, uint32_t,
                                               const uint32_t*)
{
}

void VKAPI_PTR NativeGuiDrawPushConstants(VkCommandBuffer, VkPipelineLayout,
                                          VkShaderStageFlags, uint32_t, uint32_t,
                                          const void*)
{
}

void VKAPI_PTR NativeGuiDrawIndexed(VkCommandBuffer, uint32_t, uint32_t, uint32_t,
                                    int32_t, uint32_t)
{
}

VulkanGuiOffscreenDrawNativeApi NativeGuiDrawApi()
{
  VulkanGuiOffscreenDrawNativeApi api;
  api.beginRendering = TEST::CmdBeginRendering;
  api.endRendering = TEST::CmdEndRendering;
  api.bindPipeline = NativeGuiDrawBindPipeline;
  api.setViewport = NativeGuiDrawSetViewport;
  api.setScissor = NativeGuiDrawSetScissor;
  api.bindVertexBuffers = NativeGuiDrawBindVertexBuffers;
  api.bindIndexBuffer = NativeGuiDrawBindIndexBuffer;
  api.bindDescriptorSets = NativeGuiDrawBindDescriptorSets;
  api.pushConstants = NativeGuiDrawPushConstants;
  api.drawIndexed = NativeGuiDrawIndexed;
  api.clearAttachments = TEST::CmdClearAttachments;
  return api;
}

[[maybe_unused]] bool SubmitFreshTexturedGuiFrame(VulkanRuntimeBundle& bundle,
                                                  TEST::NativeGraphState& state,
                                                  CTexture& texture)
{
  auto& frame = bundle.GuiGraph()->Frame();
  frame.SetAbortEmptyFrame(true);

  GUITextureDrawItem item;
  item.texture = &texture;
  item.sourceColorDomain = KODI::VIDEO::GuiSourceColorDomain::KodiGuiConvention();
  item.quads.resize(1);
  item.quads.front().vertices = {{{0, 0, 0, 0, 0, 0, 0},
                                 {64, 0, 0, 1, 0, 0, 0},
                                 {64, 36, 0, 1, 1, 0, 0},
                                 {0, 36, 0, 0, 1, 0, 0}}};

  const auto uploadSubmissionsBefore = state.submissions.size();
  const auto uploadEventsBefore = std::count(TEST::g_state->events.begin(),
                                             TEST::g_state->events.end(),
                                             "GuiTextureUploadBarrier") +
                                  std::count(TEST::g_state->events.begin(),
                                             TEST::g_state->events.end(),
                                             "GuiTextureUploadCopy");
  const auto firstBegin = frame.BeginFrame();
  const auto pendingConsume = firstBegin == VulkanGuiFrameStatus::SUCCESS
                                  ? frame.ConsumeDrawItem(item)
                                  : VulkanGuiConsumerStatus::FAILED;
  const auto pendingEnd = firstBegin == VulkanGuiFrameStatus::SUCCESS
                              ? frame.EndFrame()
                              : VulkanGuiFrameStatus::INVALID_STATE;
  if (firstBegin == VulkanGuiFrameStatus::SUCCESS &&
      pendingConsume == VulkanGuiConsumerStatus::RECORDED &&
      pendingEnd == VulkanGuiFrameStatus::SUCCESS)
  {
    if (state.submissions.size() != uploadSubmissionsBefore + 2)
    {
      ADD_FAILURE() << "pending-dependent GUI frame must submit the upload and the draw, "
                       "each signalling its own completion marker";
      return false;
    }
    const auto& upload = state.submissions[uploadSubmissionsBefore];
    const auto& marker = upload;
    const auto& draw = state.submissions[uploadSubmissionsBefore + 1];
    if (upload.commandBufferCount != 1 ||
        marker.signalValues.size() != 1 || marker.signalSemaphores.size() != 1 ||
        marker.signalValues[0] == 0 || draw.commandBufferCount != 1 ||
        draw.waitValues.size() != 1 || draw.waitSemaphores.size() != 1 ||
        draw.waitStages.size() != 1 || draw.signalValues.size() != 1 ||
        draw.signalSemaphores.size() != 1 ||
        draw.waitValues[0] != marker.signalValues[0] ||
        draw.waitSemaphores[0] != marker.signalSemaphores[0] ||
        draw.waitStages[0] != VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT ||
        draw.signalSemaphores[0] != marker.signalSemaphores[0] ||
        draw.signalValues[0] <= marker.signalValues[0] ||
        (!state.autoComplete && state.completedValue >= marker.signalValues[0]))
    {
      ADD_FAILURE() << "pending GUI upload must be ordered by its exact timeline and fragment wait";
      return false;
    }
    if (!state.autoComplete)
    {
      if (frame.Poll() != VulkanGuiConsumerStatus::PENDING)
      {
        ADD_FAILURE() << "GUI draw completed before its dependent submission";
        return false;
      }
      state.completedValue = marker.signalValues[0];
      if (frame.Poll() != VulkanGuiConsumerStatus::PENDING)
      {
        ADD_FAILURE() << "upload completion alone cannot retire the dependent GUI draw";
        return false;
      }
      state.completedValue = draw.signalValues[0];
    }
    if (frame.Poll() != VulkanGuiConsumerStatus::RECORDED ||
        !frame.MaterializationComplete() || !frame.HasCurrentContent())
    {
      ADD_FAILURE() << "the exact completed dependent draw did not publish GUI content";
      return false;
    }
    return true;
  }
  if (firstBegin != VulkanGuiFrameStatus::SUCCESS ||
      pendingConsume != VulkanGuiConsumerStatus::PENDING ||
      pendingEnd != VulkanGuiFrameStatus::NO_WORK)
  {
    ADD_FAILURE() << "initial GUI texture admission did not remain pending: begin="
                  << static_cast<int>(firstBegin)
                  << " consume=" << static_cast<int>(pendingConsume)
                  << " end=" << static_cast<int>(pendingEnd);
    return false;
  }
  const auto uploadEventsAfter = std::count(TEST::g_state->events.begin(),
                                            TEST::g_state->events.end(),
                                            "GuiTextureUploadBarrier") +
                                 std::count(TEST::g_state->events.begin(),
                                            TEST::g_state->events.end(),
                                            "GuiTextureUploadCopy");
  const auto commandSubmissions = std::count_if(
      state.submissions.begin() + uploadSubmissionsBefore, state.submissions.end(),
      [](const TEST::NativeGraphSubmission& submission) {
        return submission.commandBufferCount == 1;
      });
  const auto completionMarkers = std::count_if(
      state.submissions.begin() + uploadSubmissionsBefore, state.submissions.end(),
      [](const TEST::NativeGraphSubmission& submission) {
        return submission.commandBufferCount == 0 && submission.signalValues.size() == 1;
      });
  if (commandSubmissions != 1 || completionMarkers != 1 ||
      state.submissions.size() != uploadSubmissionsBefore + 2 ||
      uploadEventsAfter != uploadEventsBefore + 3)
  {
    ADD_FAILURE() << "texture upload was not one command submission plus its exact completion marker: "
                  << "queueSubmits="
                  << state.submissions.size() - uploadSubmissionsBefore
                  << " commandSubmits=" << commandSubmissions
                  << " completionMarkers=" << completionMarkers
                  << " uploadEvents=" << uploadEventsAfter - uploadEventsBefore;
    return false;
  }

  // The upload is a single exact queue submission. Make only its already-submitted timeline
  // visible, then require the first frame to remain incomplete until reconstructed from READY
  // texture content.
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  if (frame.Poll() != VulkanGuiConsumerStatus::INCOMPLETE)
  {
    ADD_FAILURE() << "pending texture unexpectedly made the GUI frame complete";
    return false;
  }

  const auto readyBegin = frame.BeginFrame();
  const auto readyConsume = readyBegin == VulkanGuiFrameStatus::SUCCESS
                                ? frame.ConsumeDrawItem(item)
                                : VulkanGuiConsumerStatus::FAILED;
  const auto readyEnd = readyBegin == VulkanGuiFrameStatus::SUCCESS
                            ? frame.EndFrame()
                            : VulkanGuiFrameStatus::INVALID_STATE;
  if (readyBegin != VulkanGuiFrameStatus::SUCCESS ||
      readyConsume != VulkanGuiConsumerStatus::RECORDED ||
      readyEnd != VulkanGuiFrameStatus::SUCCESS)
  {
    ADD_FAILURE() << "ready texture was not recorded into the successor GUI frame: begin="
                  << static_cast<int>(readyBegin)
                  << " consume=" << static_cast<int>(readyConsume)
                  << " end=" << static_cast<int>(readyEnd);
    return false;
  }

  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  const auto readyPoll = frame.Poll();
  if (readyPoll != VulkanGuiConsumerStatus::RECORDED || !frame.MaterializationComplete() ||
      !frame.HasCurrentContent())
  {
    ADD_FAILURE() << "ready texture GUI content did not complete: poll="
                  << static_cast<int>(readyPoll)
                  << " materialization=" << frame.MaterializationComplete()
                  << " currentContent=" << frame.HasCurrentContent();
    return false;
  }
  return true;
}

std::optional<VulkanRuntimeBundle::OutputRealizationInput> MakeTestPqOutputInput(
    VulkanRuntimeBundle& candidate,
    const KODI::VIDEO::PresentationTargetInstance& target,
    const VulkanNativeRuntimeApis& apis)
{
  const auto& policy = candidate.OutputPolicy();
  const auto intent = policy ? policy->MakeRealizationIntent() : std::nullopt;
  if (!intent || !target.IsStructurallyValid())
    return std::nullopt;

  VulkanRuntimeBundle::OutputRealizationInput output;
  output.intent = *intent;
  output.presentationGeneration = target.generation.value;
  output.presentationTargetIdentity = target.identity;
  output.outputPipelineApi = TEST::PipelineApi();
  output.outputImageApi = TEST::ImageApi();
  output.outputOffscreenApi = TEST::OffscreenApi();
  output.pqOutputApi = TEST::PqOutputApi();
  output.descriptorApi = TEST::DescriptorApi();
  output.presentationApi = apis.presentation;
  return output;
}

std::optional<KODI::VIDEO::PresentationTargetInstance> NominatePqPresentationTarget(
    KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan& system,
    const VulkanNativeRuntimeRecipe& recipe,
    const VulkanNativeRuntimeSnapshot& snapshot)
{
  using namespace KODI::VIDEO;
  if (!recipe.outputEnvironment.range ||
      system.PublishGuiPresentationTarget(snapshot.surfaceIdentity,
                                          snapshot.drawableGeneration) !=
          PresentationTargetCoordinatorResult::ACCEPTED)
    return std::nullopt;
  return system.GetPresentationTargetAuthority().Snapshot().preparing;
}

bool PublishOutputEnvironment(
    KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan& system,
    const VulkanNativeRuntimeRecipe& recipe)
{
  using namespace KODI::VIDEO;
  VideoColorPolicySnapshots snapshots;
  snapshots.hasOutputEnvironment = true;
  snapshots.outputEnvironment.displayQuery.status = DisplayCapabilityQueryStatus::AVAILABLE;
  snapshots.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.range = recipe.outputEnvironment.range;
  snapshots.outputEnvironment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.guiReferenceWhiteNits =
      recipe.outputEnvironment.guiReferenceWhiteNits;
  snapshots.outputEnvironment.guiReferenceWhiteProvenance =
      recipe.outputEnvironment.guiReferenceWhiteProvenance;
  return system.GetVideoColorPolicyAuthority().Publish(std::move(snapshots)).HasValidGenerations();
}

bool EstablishActiveSdrPresentationTarget(
    KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan& system,
    const VulkanNativeRuntimeSnapshot& snapshot)
{
  using namespace KODI::VIDEO;
  const auto nominated = system.PublishGuiPresentationTarget(snapshot.surfaceIdentity,
                                                            snapshot.drawableGeneration);
  if (nominated != PresentationTargetCoordinatorResult::ACCEPTED)
    return false;
  const auto state = system.GetPresentationTargetAuthority().Snapshot();
  if (!state.preparing || state.active ||
      state.preparing->identity.output.surfaceEncoding != OutputSurfaceEncoding::SDR)
    return false;
  const PresentationTargetActivationEvidence evidence{
      state.preparing->generation, state.preparing->identity,
      PresentationTargetReadiness::READY, PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY};
  const auto ticket = system.GetPresentationTargetAuthority().PrepareActivation(evidence,
                                                                                std::nullopt);
  return ticket && system.GetPresentationTargetAuthority().CommitActivation(*ticket) ==
                       PresentationTargetCoordinatorResult::ACCEPTED;
}

VulkanRuntimeFrameInput GuiOnlyFrameInput()
{
  VulkanRuntimeFrameInput input;
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB,
                    KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;
  input.compositionMode = VulkanCompositionMode::GUI_ONLY;
  return input;
}

VulkanRuntimeFrameInput GuiOnlyFrameInput(const VulkanRuntimeBundle& bundle)
{
  auto input = GuiOnlyFrameInput();
  // Use this runtime's qualified output contract and generations. A static 64x36 test contract
  // is valid for small graph fixtures but mismatches native-size output pools and is not the
  // authority for a joined runtime transition.
  input.outputTransform = bundle.OutputTransform();
  input.guiReferenceWhiteNits = bundle.OutputEnvironment()->guiReferenceWhiteNits;
  input.outputTransformGeneration = bundle.OutputTransformGeneration();
  input.realizationGeneration = bundle.RealizationGeneration();
  return input;
}

[[maybe_unused]] TEST::ScopedNativeRuntimeBuilderResult BuildGuiOnlyPqRuntime(
    TEST::NativeGraphState& state,
    KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan& system,
    VideoGraphAttachState* videoAttachState = nullptr,
    std::size_t pqOutputTargetCount = 0,
    VulkanGuiTextureUploadNativeApi textureUploadApi = {},
    VulkanGuiOffscreenDrawNativeApi guiDrawApi = NativeGuiDrawApi(),
    std::optional<KODI::WINDOWING::RuntimeOutputRequest> runtimeOutputRequest = std::nullopt)
{
  using KODI::VIDEO::OutputColorPrimaries;
  using KODI::WINDOWING::WAYLAND::WaylandNativeSurfaceSnapshot;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  TEST::ScopedNativeGraphStateBinding binding{state};

  if (!system.RequestSystemNeutralOutputPolicy(KODI::VIDEO::OutputSurfaceEncoding::SDR,
                                                OutputColorPrimaries::BT709))
    return {};
  auto recipe = TEST::GuiOnlyRecipe();
  recipe.guiGeometryApi = NativeGuiGeometryApi();
  recipe.guiTextureUploadApi = textureUploadApi;
  recipe.guiDrawApi = guiDrawApi;
  recipe.outputPolicy = WaylandVulkanOutputRealizationTestAccess::CurrentOutputPolicy(system);
  recipe.runtimeOutputRequest = runtimeOutputRequest;
  if (!PublishOutputEnvironment(system, recipe))
    return {};
  const auto snapshot = TEST::GuiOnlySnapshot(recipe, 1);
  if (!EstablishActiveSdrPresentationTarget(system, snapshot) ||
      !system.RequestSystemNeutralOutputPolicy(KODI::VIDEO::OutputSurfaceEncoding::PQ,
                                               OutputColorPrimaries::BT2020))
    return {};
  recipe.outputPolicy = WaylandVulkanOutputRealizationTestAccess::CurrentOutputPolicy(system);
  const auto pqTarget = NominatePqPresentationTarget(system, recipe, snapshot);
  if (!pqTarget)
    return {};
  if (videoAttachState)
  {
    g_videoGraphAttachState = videoAttachState;
    recipe.videoRequest = VideoGraphAttachRequest();
    recipe.videoOutputPreparationIntent.emplace();
    auto& intent = *recipe.videoOutputPreparationIntent;
    intent.sourceIdentity = {9, 41, 3};
    intent.intentGeneration = 7;
    intent.rendererLifecycleGeneration = 11;
    intent.rendererExecutionGeneration = 12;
    intent.rendererPolicyGeneration = 13;
    intent.displayPolicyGeneration = recipe.outputEnvironment.displayGeneration;
    intent.settingsPolicyGeneration = recipe.outputEnvironment.settingsGeneration;
    intent.outputPolicyAuthorityIdentity = recipe.outputPolicy.authorityIdentity;
    intent.outputPolicyGeneration = recipe.outputPolicy.generation;
    intent.presentationTargetGeneration = pqTarget->generation;
    intent.presentationTargetIdentity = pqTarget->identity;
    intent.desiredEncoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
    intent.desiredMode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
    intent.desiredOutputState = MakePqOutputState();
    intent.outputImageDescription = MakePqDescriptionContract(pqTarget->identity.output.range);
    if (!intent.IsValid())
      return {};
  }
  auto apis = TEST::NativeApis();
  apis.surfaceFacts.getFormats = PackedTenBitPqSurfaceFormats;
  auto resolver = [&system, &apis, &pqTarget, videoAttachState, pqOutputTargetCount](
                      VulkanRuntimeBundle& candidate,
                      const VulkanNativeRuntimeSnapshot& fresh)
      -> std::optional<VulkanRuntimeBundle::OutputRealizationInput> {
    if (videoAttachState)
      return MakeTestPqOutputInput(candidate, *pqTarget, apis);

    const WaylandNativeSurfaceSnapshot native{fresh.display, fresh.surface,
                                              fresh.surfaceIdentity, fresh.geometry,
                                              std::nullopt, 0};
    auto output = WaylandVulkanOutputRealizationTestAccess::BuildOutputRealizationInput(
        system, candidate, native);
    if (!output)
      return std::nullopt;
    output->outputPipelineApi = TEST::PipelineApi();
    output->outputImageApi = TEST::ImageApi();
    output->outputOffscreenApi = TEST::OffscreenApi();
    output->pqOutputApi = TEST::PqOutputApi();
    output->descriptorApi = TEST::DescriptorApi();
    output->presentationApi = apis.presentation;
    if (pqOutputTargetCount != 0)
      output->pqOutputTargetCount = pqOutputTargetCount;
    return output;
  };
  auto result = VulkanNativeRuntimeBuilder::CreateFromRecipe(recipe, snapshot, resolver, apis);
  return {std::move(binding), std::move(result)};
}

[[maybe_unused]] bool CommitAndActivatePreparedPqRuntime(VulkanRuntimeBundle& bundle)
{
  const auto committed = bundle.CommitPresentation(nullptr);
  return committed.Succeeded() && bundle.RealizationGeneration() != 0 && bundle.Activate() &&
         bundle.IsActive();
}

[[maybe_unused]] bool CompleteGuiAndStartComposition(VulkanRuntimeBundle& bundle,
                                                     TEST::NativeGraphState& state)
{
  const auto* const publicationBefore = bundle.OutputGraph()->Publication().Current()
                                            ? &*bundle.OutputGraph()->Publication().Current()
                                            : nullptr;
  const auto publicationHandleBefore = publicationBefore
                                           ? std::optional{publicationBefore->view.handle}
                                           : std::nullopt;
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  const auto polled = bundle.GuiGraph()->Frame().Poll();
  if (polled != VulkanGuiConsumerStatus::RECORDED)
  {
    ADD_FAILURE() << "GUI-only activation fixture could not reconcile its exact GUI frame: "
                  << "consumerPoll=" << static_cast<int>(polled)
                  << " executorState="
                  << static_cast<int>(bundle.GuiGraph()->Frame().State())
                  << " completedTimeline=" << state.completedValue;
    return false;
  }
  const auto advanced = bundle.FrameCoordinator()->Advance(GuiOnlyFrameInput(bundle));
  const auto* const publicationAfter = bundle.OutputGraph()->Publication().Current()
                                           ? &*bundle.OutputGraph()->Publication().Current()
                                           : nullptr;
  const bool completedIntoPublication =
      advanced == VulkanRuntimeFrameCoordinatorStatus::COMPLETE &&
      publicationAfter &&
      (!publicationHandleBefore || publicationAfter->view.handle != *publicationHandleBefore);
  if (advanced != VulkanRuntimeFrameCoordinatorStatus::PENDING && !completedIntoPublication)
    ADD_FAILURE() << "GUI-only activation fixture did not enter the expected composition state: "
                  << "advance=" << static_cast<int>(advanced)
                  << " coordinator=" << static_cast<int>(bundle.FrameCoordinator()->State())
                  << " guiState=" << static_cast<int>(bundle.GuiGraph()->Frame().State())
                  << " publication="
                  << bundle.OutputGraph()->Publication().Current().has_value();
  return advanced == VulkanRuntimeFrameCoordinatorStatus::PENDING || completedIntoPublication;
}

[[maybe_unused]] void QualifySteadyStateNoImageCallbackRetry(
    KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan& system,
    TEST::NativeGraphState& state,
    uint32_t previouslyPresented,
    bool requireIssueOrdering = false,
    bool deferAcquire = false)
{
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;
  bool callbackReady = true;
  uint64_t callbackGeneration = 71;
  WaylandVulkanOutputRealizationTestAccess::SetFrameCallbackGateForTesting(
      system, [&](uint64_t& completedGeneration)
      {
        completedGeneration = callbackReady ? callbackGeneration : 0;
        return callbackReady;
      });
  uint64_t nextFeedbackId = 8100;
  uint64_t cancelledFeedbackId{};
  uint64_t associatedFeedbackId{};
  unsigned int associations{};
  uint32_t presentsAtAssociation{};
  unsigned int callbackArms{};
  unsigned int callbackCancellations{};
  unsigned int callbackOnlyCommits{};
  WaylandVulkanOutputRealizationTestAccess::SetWsiAcquireRetryHooksForTesting(
      system,
      [&](bool requestFeedback, bool) { return requestFeedback ? ++nextFeedbackId : 0; },
      [&](uint64_t feedbackId, uint64_t authority)
      {
        associatedFeedbackId = feedbackId;
        ++associations;
        presentsAtAssociation = state.presents;
        return feedbackId != 0 && authority == 0;
      },
      [&](uint64_t feedbackId)
      {
        cancelledFeedbackId = feedbackId;
        return feedbackId != 0;
      },
      [&] { ++callbackArms; }, [&] { ++callbackCancellations; });
  WaylandVulkanOutputRealizationTestAccess::SetMainSurfaceCommitForTesting(
      system, [&] { ++callbackOnlyCommits; });

  state.acquireResult = VK_NOT_READY;
  const auto acquisitionsBeforeNoImage = state.acquisitions;
  ASSERT_TRUE(system.PrepareRenderFrame());
  ASSERT_TRUE(system.BeginRender());
  ASSERT_TRUE(system.EndRender());
  system.PresentRender(true, false);
  EXPECT_EQ(state.acquisitions, acquisitionsBeforeNoImage + 1)
      << "the exact completed callback permits one WSI acquire attempt";
  EXPECT_EQ(state.presents, previouslyPresented)
      << "VK_NOT_READY must not be treated as a native submission";
  EXPECT_EQ(callbackArms, 1U);
  EXPECT_EQ(callbackCancellations, 0U)
      << "the newly armed callback must survive the no-image result";
  if (!requireIssueOrdering)
  {
    EXPECT_EQ(cancelledFeedbackId, nextFeedbackId)
        << "feedback bound to the callback-only commit must be cancelled by exact ID";
  }
  EXPECT_EQ(associations, 0U)
      << "a no-image result cannot associate native feedback";
  EXPECT_EQ(callbackOnlyCommits, 1U);

  callbackReady = false;
  for (unsigned int opportunity = 0; opportunity < 4; ++opportunity)
  {
    EXPECT_FALSE(system.PrepareRenderFrame())
        << "pending callback opportunities process no additional WSI acquire";
    EXPECT_EQ(state.acquisitions, acquisitionsBeforeNoImage + 1);
    EXPECT_EQ(state.presents, previouslyPresented);
  }

  callbackReady = true;
  ++callbackGeneration;
  state.acquireResult = VK_SUCCESS;
  if (deferAcquire)
  {
    const auto* runtime = system.RuntimeBundle();
    ASSERT_TRUE(runtime && runtime->WaylandTarget());
    const auto* swapchain = runtime->WaylandTarget()->Target().Swapchain();
    ASSERT_TRUE(swapchain && swapchain->HostObservableAcquireEnabled());
    state.acquireFenceStatus = VK_NOT_READY;
  }
  const auto acquisitionsBeforeReady = state.acquisitions;
  ASSERT_TRUE(system.PrepareRenderFrame());
  ASSERT_TRUE(system.BeginRender());
  ASSERT_TRUE(system.EndRender());
  system.PresentRender(true, false);
  EXPECT_EQ(state.acquisitions, acquisitionsBeforeReady + 1)
      << "one exact callback completion reopens exactly one native attempt";
  if (deferAcquire)
  {
    EXPECT_EQ(state.presents, previouslyPresented);
    EXPECT_EQ(associations, 0U);
    const auto acceptedFeedbackId = nextFeedbackId;
    const auto acceptedAcquisitions = state.acquisitions;
    state.acquireFenceStatus = VK_SUCCESS;
    auto* runtime = system.RuntimeBundle();
    ASSERT_TRUE(runtime);
    for (unsigned int pass = 0; pass < 4 && state.presents == previouslyPresented; ++pass)
      static_cast<void>(runtime->ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN));
    EXPECT_EQ(state.acquisitions, acceptedAcquisitions)
        << "deferred issue must resume the acquired image, not acquire another";
    ASSERT_EQ(state.presents, previouslyPresented + 1);
    EXPECT_EQ(associations, 1U)
        << "deferred native issue must associate feedback exactly once";
    EXPECT_EQ(associatedFeedbackId, acceptedFeedbackId)
        << "deferred native issue must retain the exact accepted feedback identity";
    EXPECT_EQ(presentsAtAssociation, previouslyPresented)
        << "feedback must be associated before the native call";
    return;
  }
  EXPECT_EQ(state.presents, previouslyPresented + 1);
  if (requireIssueOrdering)
  {
    EXPECT_EQ(associations, 1U);
    EXPECT_EQ(presentsAtAssociation, previouslyPresented)
        << "feedback must be associated before the native call";
  }
  EXPECT_EQ(associatedFeedbackId, nextFeedbackId)
      << "the accepted image receives its own feedback request, not the cancelled one";
  EXPECT_EQ(callbackOnlyCommits, 1U);
  EXPECT_EQ(callbackCancellations, 0U);
  system.PresentRender(true, false);
  EXPECT_EQ(state.presents, previouslyPresented + 1)
      << "repeated owner progression cannot duplicate the accepted output";
}

[[maybe_unused]] VulkanSdrWaylandPresentationReceipt PresentCurrentOutput(
    VulkanRuntimeBundle& bundle)
{
  const auto& native = bundle.WaylandTarget()->Target().Identity();
  VulkanSdrWaylandPresentationRequest request;
  request.publication = &bundle.OutputGraph()->Publication();
  request.targetIdentity = TEST::PresentationIdentity(native.surface, native.drawable);
  request.targetGeneration = {native.presentationGeneration};
  request.geometry = bundle.WaylandTarget()->Geometry();
  request.surfaceIdentity = native.surface;
  request.drawableGeneration = native.drawable;
  request.realization = bundle.WaylandTarget()->Realization();
  request.executionContext = bundle.CompositionGraph()->ExecutionContext();
  request.realizationGeneration = native.swapchainGeneration;
  request.semaphoreIndex = 0;
  return bundle.PresentationGraph()->Coordinator().Present(request);
}

struct CandidateDescriptionFacts
{
  uint32_t setImageDescriptionCalls{};
  uint32_t surfaceCommitCalls{};
  uint32_t restoreCalls{};
  uint32_t destroyCalls{};
};

class CCandidateDescriptionExecutor final
  : public KODI::WINDOWING::WAYLAND::IWaylandImageDescriptionOwnerExecutor
{
public:
  using Task = KODI::WINDOWING::WAYLAND::WaylandImageDescriptionOwnerTask;

  KODI::WINDOWING::WAYLAND::WaylandImageDescriptionOwnerTaskEnqueueResult Enqueue(
      Task task) override
  {
    if (!task.execute || !task.reconcile)
      return KODI::WINDOWING::WAYLAND::WaylandImageDescriptionOwnerTaskEnqueueResult::INVALID_TASK;
    if (m_ownerUnavailableForTesting)
      return KODI::WINDOWING::WAYLAND::WaylandImageDescriptionOwnerTaskEnqueueResult::
          OWNER_UNAVAILABLE;
    m_tasks.emplace_back(std::move(task));
    return KODI::WINDOWING::WAYLAND::WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED;
  }

  size_t Drain()
  {
    size_t executed{};
    while (!m_tasks.empty())
    {
      auto task = std::move(m_tasks.front());
      m_tasks.erase(m_tasks.begin());
      m_executing = true;
      try
      {
        task.execute();
      }
      catch (...)
      {
        task.reconcile();
      }
      if (task.ownerCompletionWake)
      {
        task.ownerCompletionWake();
        if (m_duplicateCompletionForTesting)
          task.ownerCompletionWake();
      }
      m_executing = false;
      ++executed;
    }
    return executed;
  }

  // Only the fake protocol owner survives the window-system fixture. Complete
  // its accepted retirement work, but reconcile other abandoned operations
  // without marshalling new attachments or waking the destroyed app owner.
  void DrainAfterRuntimeDestruction()
  {
    using KODI::WINDOWING::WAYLAND::WaylandOwnerTaskPurpose;
    while (!m_tasks.empty())
    {
      auto task = std::move(m_tasks.front());
      m_tasks.erase(m_tasks.begin());
      m_executing = true;
      if (task.diagnosticPurpose ==
              static_cast<uint8_t>(WaylandOwnerTaskPurpose::IMAGE_DESCRIPTION_RETIREMENT) &&
          !task.ownerCompletionWake)
      {
        try
        {
          task.execute();
        }
        catch (...)
        {
          task.reconcile();
        }
      }
      else
        task.reconcile();
      m_executing = false;
    }
  }

  [[nodiscard]] size_t PendingCount() const noexcept { return m_tasks.size(); }
  [[nodiscard]] bool IsExecuting() const noexcept { return m_executing; }
  void SetExecuting(bool executing) noexcept { m_executing = executing; }
  void SetOwnerUnavailableForTesting(bool unavailable) noexcept
  {
    m_ownerUnavailableForTesting = unavailable;
  }
  void SetDuplicateCompletionForTesting(bool duplicate) noexcept
  {
    m_duplicateCompletionForTesting = duplicate;
  }

private:
  std::vector<Task> m_tasks;
  bool m_executing{};
  bool m_ownerUnavailableForTesting{};
  bool m_duplicateCompletionForTesting{};
};

class CCandidateDescriptionResource final
  : public KODI::WINDOWING::WAYLAND::IWaylandImageDescriptionPreparationResource
{
public:
  CCandidateDescriptionResource(std::shared_ptr<CandidateDescriptionFacts> facts,
                                CCandidateDescriptionExecutor& executor)
    : m_facts(std::move(facts)), m_executor(executor)
  {
  }

  void ArmCallbacks() override {}
  bool AttachOnOwnerThread() override
  {
    ++m_facts->setImageDescriptionCalls;
    ++m_facts->surfaceCommitCalls;
    return m_executor.IsExecuting();
  }
  bool RestoreOnOwnerThread() override
  {
    ++m_facts->setImageDescriptionCalls;
    ++m_facts->surfaceCommitCalls;
    ++m_facts->restoreCalls;
    return m_executor.IsExecuting();
  }
  void DestroyOnOwnerThread() override
  {
    EXPECT_TRUE(m_executor.IsExecuting());
    ++m_facts->destroyCalls;
  }
  bool ReleaseAfterTerminalFailure() override { return false; }

private:
  std::shared_ptr<CandidateDescriptionFacts> m_facts;
  CCandidateDescriptionExecutor& m_executor;
};

class CCandidateDescriptionBackend final
  : public KODI::WINDOWING::WAYLAND::IWaylandImageDescriptionPreparationBackend
{
public:
  using Callback = KODI::WINDOWING::WAYLAND::CWaylandImageDescriptionPreparationCallback;
  using Snapshot = KODI::WINDOWING::WAYLAND::WaylandImageDescriptionPreparationSnapshot;

  explicit CCandidateDescriptionBackend(CCandidateDescriptionExecutor& executor)
    : m_executor(executor)
  {
  }

  std::shared_ptr<KODI::WINDOWING::WAYLAND::IWaylandImageDescriptionPreparationResource> Create(
      const Snapshot&, const Callback& callback) override
  {
    callbacks.emplace_back(callback);
    facts.emplace_back(std::make_shared<CandidateDescriptionFacts>());
    return std::make_shared<CCandidateDescriptionResource>(facts.back(), m_executor);
  }

  CCandidateDescriptionExecutor& m_executor;
  std::vector<Callback> callbacks;
  std::vector<std::shared_ptr<CandidateDescriptionFacts>> facts;
};

class CJoinedReadyProgressionDispatcher final
  : public KODI::WINDOWING::WAYLAND::IWaylandImageDescriptionPreparationEventDispatcher
{
public:
  void Post(KODI::WINDOWING::WAYLAND::WaylandImageDescriptionPreparationEvent event) override
  {
    if (event.kind ==
        KODI::WINDOWING::WAYLAND::WaylandImageDescriptionPreparationEventKind::READY)
    {
      events.emplace_back(event);
      if (scheduleOwnerProgression)
        scheduleOwnerProgression();
    }
  }

  std::function<void()> scheduleOwnerProgression;
  std::vector<KODI::WINDOWING::WAYLAND::WaylandImageDescriptionPreparationEvent> events;
};

struct CJoinedCandidateDescriptionHarness
{
  std::shared_ptr<CCandidateDescriptionExecutor> executor{
      std::make_shared<CCandidateDescriptionExecutor>()};
  CCandidateDescriptionBackend backend{*executor};
  std::shared_ptr<CJoinedReadyProgressionDispatcher> readyDispatcher{
      std::make_shared<CJoinedReadyProgressionDispatcher>()};
  KODI::WINDOWING::WAYLAND::CWaylandImageDescriptionPreparationFactory factory{
      backend, executor, readyDispatcher};
  bool deferNextReady{};
  size_t preparationCount{};

  ~CJoinedCandidateDescriptionHarness()
  {
    readyDispatcher->scheduleOwnerProgression = {};
    executor->DrainAfterRuntimeDestruction();
    EXPECT_EQ(executor->PendingCount(), 0U);
  }

  std::shared_ptr<KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner> Prepare(
      KODI::VIDEO::OutputOwnerInstanceIdentity candidate,
      uint64_t runtimeGeneration,
      KODI::VIDEO::OutputPolicyGenerationIdentity policy,
      KODI::VIDEO::OutputImageDescriptionContract parameters,
      KODI::WINDOWING::PresentationSurfaceIdentity surface,
      KODI::WINDOWING::PresentationDrawableGeneration drawable,
      const KODI::WINDOWING::WAYLAND::WaylandCandidateImageDescriptionAuthoritySnapshot& authority)
  {
    const auto& publication = authority.publication;
    const KODI::WINDOWING::WAYLAND::WaylandCandidateImageDescriptionIdentity identity{
        candidate, runtimeGeneration, policy, authority.colorManagerOwnerIdentity,
        publication.activeGlobalName, publication.activeBindingGeneration,
        publication.snapshot.generation, surface, drawable};
    auto owner = KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner::Prepare(
        identity, parameters, factory);
    if (!owner || backend.callbacks.empty())
      return {};
    ++preparationCount;
    executor->Drain();
    if (std::exchange(deferNextReady, false))
      return owner;
    if (backend.callbacks.back().Ready() !=
        KODI::WINDOWING::WAYLAND::WaylandImageDescriptionCallbackResult::ACCEPTED)
      return {};
    executor->Drain();
    return owner;
  }

  bool CompletePending()
  {
    if (backend.callbacks.empty())
      return false;
    executor->Drain();
    if (backend.callbacks.back().Ready() !=
        KODI::WINDOWING::WAYLAND::WaylandImageDescriptionCallbackResult::ACCEPTED)
      return false;
    executor->Drain();
    return true;
  }
};
} // namespace


class VulkanNativeRuntimeBuilderTest : public ::testing::Test
{
};

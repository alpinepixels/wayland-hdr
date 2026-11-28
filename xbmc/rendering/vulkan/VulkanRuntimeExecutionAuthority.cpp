#include "VulkanRuntimeExecutionAuthority.h"

#include "VulkanRuntimeBundle.h"

#include "utils/log.h"

#include <cassert>
#include <limits>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
namespace
{
void LogExecutionAuthorityMutation(
    const char* operation,
    const char* reason,
    const VulkanRuntimeExecutionAuthority::RecordHandle& activeBefore,
    const VulkanRuntimeExecutionAuthority::RecordHandle& candidateBefore,
    const VulkanRuntimeExecutionAuthority::RecordHandle& activeAfter,
    const VulkanRuntimeExecutionAuthority::RecordHandle& candidateAfter)
{
  const auto logRecord = [](const char* role,
                            const VulkanRuntimeExecutionAuthority::RecordHandle& record)
  {
    auto* runtime = record ? record->Runtime() : nullptr;
    const auto policy = runtime ? runtime->OutputPolicy() : std::nullopt;
    const auto environment = runtime ? runtime->OutputEnvironment() : std::nullopt;
    const auto& target = runtime ? runtime->OutputPresentationTargetIdentity()
                                 : KODI::VIDEO::PresentationTargetIdentity{};
    CLog::Log(LOGINFO,
              "VULKAN-RUNTIME-EXECUTION-AUTHORITY-RECORD role={} published={} owner={} "
              "runtimeGeneration={} authorityGeneration={} executionContextGeneration={} "
              "outputPolicy={} outputEncoding={} outputEnvironmentDisplay={} "
              "outputEnvironmentSettings={} ptaSurface={} ptaDrawable={} ptaGeneration={} "
              "graphComposition={} graphGui={} graphVideo={} outstandingLeases={}",
              role, static_cast<bool>(record), record ? record->OwnerIdentity().value : 0,
              record ? record->RuntimeGeneration() : 0,
              record ? record->AuthorityGeneration() : 0,
              record ? record->ExecutionContext().contextGeneration : 0,
              policy.has_value(), policy ? static_cast<int>(policy->encoding) : -1,
              environment ? environment->Identity().displayGeneration : 0,
              environment ? environment->Identity().settingsGeneration : 0,
              target.surface.generation, target.drawable.value,
              runtime ? runtime->OutputPresentationTargetGeneration() : 0,
              runtime && runtime->CompositionGraph(), runtime && runtime->GuiGraph(),
              runtime && runtime->VideoGraphForExecution(), record ? record->OutstandingLeases() : 0);
  };
  CLog::Log(LOGINFO, "VULKAN-RUNTIME-EXECUTION-AUTHORITY operation={} reason={}", operation,
            reason ? reason : "UNSPECIFIED_CALLER");
  logRecord("ACTIVE_BEFORE", activeBefore);
  logRecord("CANDIDATE_BEFORE", candidateBefore);
  logRecord("ACTIVE_AFTER", activeAfter);
  logRecord("CANDIDATE_AFTER", candidateAfter);
}
// Owner-thread observation only. Decoder-thread planning reads copied values, not native state.
std::optional<GraphicsExecutionContextIdentity> ObservePlanningContext(
    const std::shared_ptr<VulkanRuntimeFoundation>& foundation,
    const std::optional<GraphicsPhysicalDeviceIdentity>& observedDevice) noexcept
{
  if (!foundation || !foundation->HasDevice() || foundation->Device().Get() == VK_NULL_HANDLE)
    return std::nullopt;
  const auto context = foundation->Device().ExecutionContext();
  if (!context.IsValid() || (observedDevice && *observedDevice != context.physicalDevice))
    return std::nullopt;
  try
  {
    if (foundation->ObserveShutdown().status == VulkanCommandShutdownObservationStatus::TERMINAL_FAILURE)
      return std::nullopt;
  }
  catch (...)
  {
    return std::nullopt;
  }
  return context;
}
} // namespace

VulkanRuntimeExecutionAuthority::Record::Record(
    std::shared_ptr<VulkanRuntimeBundle> runtime, uint64_t authorityGeneration) noexcept
  : m_runtime(std::move(runtime)),
    m_owner(m_runtime ? m_runtime->OwnerInstanceIdentity()
                      : KODI::VIDEO::OutputOwnerInstanceIdentity{}),
    m_runtimeGeneration(m_runtime ? m_runtime->Generation() : 0),
    m_authorityGeneration(authorityGeneration),
    m_executionContext(m_runtime && m_runtime->Foundation()
                           ? m_runtime->Foundation()->Device().ExecutionContext()
                           : GraphicsExecutionContextIdentity{}),
    m_outputPolicyValid(m_runtime && m_runtime->OutputPolicy() &&
                        m_runtime->OutputPolicy()->IsValid())
{
  if (m_outputPolicyValid)
  {
    m_outputEncoding = m_runtime->OutputPolicy()->encoding;
    m_outputPrimaries = m_runtime->OutputPolicy()->outputPrimaries;
  }
}

VulkanRuntimeExecutionAuthority::Lease::~Lease()
{
  Release();
}

VulkanRuntimeExecutionAuthority::Lease::Lease(Lease&& other) noexcept
  : m_record(std::move(other.m_record)), m_route(other.m_route)
{
}

VulkanRuntimeExecutionAuthority::Lease& VulkanRuntimeExecutionAuthority::Lease::operator=(
    Lease&& other) noexcept
{
  if (this != &other)
  {
    Release();
    m_record = std::move(other.m_record);
    m_route = other.m_route;
  }
  return *this;
}

void VulkanRuntimeExecutionAuthority::Lease::Release() noexcept
{
  if (!m_record)
    return;
  const auto previous = m_record->m_leaseCount.fetch_sub(1, std::memory_order_acq_rel);
  assert(previous != 0);
  static_cast<void>(previous);
  m_record.reset();
}

VulkanRuntimeExecutionAuthority::GraphLifetimePin::~GraphLifetimePin()
{
  Release();
}

VulkanRuntimeExecutionAuthority::GraphLifetimePin::GraphLifetimePin(
    GraphLifetimePin&& other) noexcept
  : m_runtime(std::move(other.m_runtime)), m_graph(std::exchange(other.m_graph, nullptr))
{
}

VulkanRuntimeExecutionAuthority::GraphLifetimePin&
VulkanRuntimeExecutionAuthority::GraphLifetimePin::operator=(GraphLifetimePin&& other) noexcept
{
  if (this != &other)
  {
    Release();
    m_runtime = std::move(other.m_runtime);
    m_graph = std::exchange(other.m_graph, nullptr);
  }
  return *this;
}

void VulkanRuntimeExecutionAuthority::GraphLifetimePin::Release() noexcept
{
  if (!m_runtime)
  {
    m_graph = nullptr;
    return;
  }
  m_graph = nullptr;
  VulkanRuntimeExecutionAuthority::ReleaseGraphLifetimePin(std::move(m_runtime));
}

VulkanRuntimeExecutionAuthority::RecordHandle VulkanRuntimeExecutionAuthority::CreateRecord(
    const std::shared_ptr<VulkanRuntimeBundle>& runtime) noexcept
{
  if (!runtime)
    return {};

  try
  {
    std::lock_guard lock(m_mutex);
    if (m_nextAuthorityGeneration == 0 ||
        m_nextAuthorityGeneration == std::numeric_limits<uint64_t>::max())
      return {};
    return RecordHandle{new Record{runtime, m_nextAuthorityGeneration++}};
  }
  catch (...)
  {
    return {};
  }
}

void VulkanRuntimeExecutionAuthority::PublishActive(RecordHandle record, const char* reason) noexcept
{
  RecordHandle activeBefore;
  RecordHandle candidateBefore;
  RecordHandle activeAfter;
  RecordHandle candidateAfter;
  {
    std::lock_guard lock(m_mutex);
    activeBefore = m_active;
    candidateBefore = m_candidate;
    m_active = std::move(record);
    if (m_active)
      m_prospectiveColorEvidence.reset();
    activeAfter = m_active;
    candidateAfter = m_candidate;
  }
  LogExecutionAuthorityMutation("PUBLISH_ACTIVE", reason, activeBefore, candidateBefore,
                                activeAfter, candidateAfter);
}

void VulkanRuntimeExecutionAuthority::PublishActiveAndClearCandidate(RecordHandle record,
                                                                     const char* reason) noexcept
{
  RecordHandle activeBefore;
  RecordHandle candidateBefore;
  RecordHandle activeAfter;
  RecordHandle candidateAfter;
  {
    std::lock_guard lock(m_mutex);
    activeBefore = m_active;
    candidateBefore = m_candidate;
    m_candidate.reset();
    m_active = std::move(record);
    if (m_active)
      m_prospectiveColorEvidence.reset();
    activeAfter = m_active;
    candidateAfter = m_candidate;
  }
  LogExecutionAuthorityMutation("PUBLISH_ACTIVE_CLEAR_CANDIDATE", reason, activeBefore,
                                candidateBefore, activeAfter, candidateAfter);
}

bool VulkanRuntimeExecutionAuthority::ReplaceActive(RecordHandle expected,
                                                     RecordHandle replacement,
                                                     const char* reason) noexcept
{
  if (!expected || !replacement)
    return false;
  RecordHandle activeBefore;
  RecordHandle candidateBefore;
  RecordHandle activeAfter;
  RecordHandle candidateAfter;
  {
    std::lock_guard lock(m_mutex);
    if (m_active != expected)
      return false;
    activeBefore = m_active;
    candidateBefore = m_candidate;
    m_active = std::move(replacement);
    if (m_active)
      m_prospectiveColorEvidence.reset();
    activeAfter = m_active;
    candidateAfter = m_candidate;
  }
  LogExecutionAuthorityMutation("REPLACE_ACTIVE", reason, activeBefore, candidateBefore,
                                activeAfter, candidateAfter);
  return true;
}

bool VulkanRuntimeExecutionAuthority::HandoffActiveToCandidate(
    RecordHandle expectedActive, RecordHandle expectedCandidate, const char* reason) noexcept
{
  if (!expectedActive || !expectedCandidate)
    return false;
  RecordHandle activeBefore;
  RecordHandle candidateBefore;
  RecordHandle activeAfter;
  RecordHandle candidateAfter;
  {
    std::lock_guard lock(m_mutex);
    if (m_active != expectedActive || (m_candidate && m_candidate != expectedCandidate))
      return false;
    activeBefore = m_active;
    candidateBefore = m_candidate;
    m_candidate.reset();
    m_active = std::move(expectedCandidate);
    if (m_active)
      m_prospectiveColorEvidence.reset();
    activeAfter = m_active;
    candidateAfter = m_candidate;
  }
  LogExecutionAuthorityMutation("HANDOFF_ACTIVE_TO_CANDIDATE", reason, activeBefore,
                                candidateBefore, activeAfter, candidateAfter);
  return true;
}

void VulkanRuntimeExecutionAuthority::PublishCandidate(RecordHandle record, const char* reason) noexcept
{
  RecordHandle activeBefore;
  RecordHandle candidateBefore;
  RecordHandle activeAfter;
  RecordHandle candidateAfter;
  {
    std::lock_guard lock(m_mutex);
    activeBefore = m_active;
    candidateBefore = m_candidate;
    if (record && m_prospectiveColorEvidence &&
        (record->ExecutionContext() != m_prospectiveColorEvidence->context ||
         m_prospectiveColorEvidence->foundation.owner_before(record->Runtime()->FoundationDomain()) ||
         record->Runtime()->FoundationDomain().owner_before(m_prospectiveColorEvidence->foundation)))
      m_prospectiveColorEvidence.reset();
    m_candidate = std::move(record);
    activeAfter = m_active;
    candidateAfter = m_candidate;
  }
  LogExecutionAuthorityMutation("PUBLISH_CANDIDATE", reason, activeBefore, candidateBefore,
                                activeAfter, candidateAfter);
}

void VulkanRuntimeExecutionAuthority::ClearActive(const RecordHandle& expected,
                                                  const char* reason) noexcept
{
  RecordHandle activeBefore;
  RecordHandle candidateBefore;
  RecordHandle activeAfter;
  RecordHandle candidateAfter;
  {
    std::lock_guard lock(m_mutex);
    if (expected && m_active != expected)
      return;
    activeBefore = m_active;
    candidateBefore = m_candidate;
    m_active.reset();
    activeAfter = m_active;
    candidateAfter = m_candidate;
  }
  if (activeBefore != activeAfter)
    LogExecutionAuthorityMutation("CLEAR_ACTIVE", reason, activeBefore, candidateBefore,
                                  activeAfter, candidateAfter);
}

void VulkanRuntimeExecutionAuthority::ClearCandidate(const RecordHandle& expected,
                                                     const char* reason) noexcept
{
  RecordHandle activeBefore;
  RecordHandle candidateBefore;
  RecordHandle activeAfter;
  RecordHandle candidateAfter;
  {
    std::lock_guard lock(m_mutex);
    if (expected && m_candidate != expected)
      return;
    activeBefore = m_active;
    candidateBefore = m_candidate;
    m_candidate.reset();
    activeAfter = m_active;
    candidateAfter = m_candidate;
  }
  if (candidateBefore != candidateAfter)
    LogExecutionAuthorityMutation("CLEAR_CANDIDATE", reason, activeBefore, candidateBefore,
                                  activeAfter, candidateAfter);
}

void VulkanRuntimeExecutionAuthority::ClearAll(const char* reason) noexcept
{
  RecordHandle activeBefore;
  RecordHandle candidateBefore;
  {
    std::lock_guard lock(m_mutex);
    activeBefore = m_active;
    candidateBefore = m_candidate;
    m_candidate.reset();
    m_active.reset();
    m_prospectiveColorEvidence.reset();
  }
  if (activeBefore || candidateBefore)
    LogExecutionAuthorityMutation("CLEAR_ALL", reason, activeBefore, candidateBefore, {}, {});
}

void VulkanRuntimeExecutionAuthority::PublishProspectiveColorCapabilities(
    const std::shared_ptr<VulkanRuntimeFoundation>& foundation,
    KODI::VIDEO::RendererColorCapabilities capabilities,
    const std::optional<GraphicsPhysicalDeviceIdentity>& observedDevice) noexcept
{
  std::lock_guard lock(m_mutex);
  m_prospectiveColorEvidence.reset();
  if (const auto context = ObservePlanningContext(foundation, observedDevice);
      context && capabilities.sourceImport != KODI::VIDEO::SourceImportCapability::UNSUPPORTED)
    m_prospectiveColorEvidence = ProspectiveColorEvidence{
        foundation, *context, std::move(capabilities)};
}

void VulkanRuntimeExecutionAuthority::ClearProspectiveColorCapabilities() noexcept
{
  std::lock_guard lock(m_mutex);
  m_prospectiveColorEvidence.reset();
}

void VulkanRuntimeExecutionAuthority::ValidateProspectiveColorCapabilities(
    const std::optional<GraphicsPhysicalDeviceIdentity>& observedDevice) noexcept
{
  std::lock_guard lock(m_mutex);
  if (!m_prospectiveColorEvidence)
    return;
  const auto context = ObservePlanningContext(
      m_prospectiveColorEvidence->foundation.lock(), observedDevice);
  if (!context || *context != m_prospectiveColorEvidence->context)
    m_prospectiveColorEvidence.reset();
}

std::optional<KODI::VIDEO::RendererColorCapabilities>
VulkanRuntimeExecutionAuthority::ProspectiveColorCapabilities() const noexcept
{
  std::lock_guard lock(m_mutex);
  if (!m_prospectiveColorEvidence || m_prospectiveColorEvidence->foundation.expired())
    return std::nullopt;
  return m_prospectiveColorEvidence->capabilities;
}

void VulkanRuntimeExecutionAuthority::SetCanonicalSourceLifetimeAuthority(
    ::VideoSourceLifetimeIdentity lifetime) noexcept
{
  // Keep exact record handles alive and execution selection stable until both graph mutexes have
  // been acquired and updated. Runtime graphs are detached only at the owner-thread terminal
  // boundary after RenderManager has joined producers and destroyed the renderer.
  std::lock_guard authorityLock(m_mutex);
  const RecordHandle active = m_active;
  const RecordHandle candidate = m_candidate;
  auto activePin = PinGraphForRecord(active);
  auto candidatePin = candidate == active ? GraphLifetimePin{} : PinGraphForRecord(candidate);
  VulkanRuntimeVideoGraph::SetCanonicalSourceLifetimeAuthorityPair(
      activePin.Graph(), candidatePin.Graph(), lifetime);
}

VulkanRuntimeExecutionAuthority::Lease VulkanRuntimeExecutionAuthority::Pin(
    RecordHandle record, Route route) noexcept
{
  if (!record)
    return {};
  uint64_t count = record->m_leaseCount.load(std::memory_order_relaxed);
  while (count != std::numeric_limits<uint64_t>::max())
  {
    if (record->m_leaseCount.compare_exchange_weak(count, count + 1,
                                                   std::memory_order_acq_rel,
                                                   std::memory_order_relaxed))
      return Lease{std::move(record), route};
  }
  return {};
}

VulkanRuntimeExecutionAuthority::Lease VulkanRuntimeExecutionAuthority::DuplicateLease(
    const Lease& selected) const noexcept
{
  if (!selected.m_record)
    return {};
  std::lock_guard lock(m_mutex);
  const bool current = selected.m_route == Route::STAGED_CANDIDATE
                           ? m_candidate == selected.m_record || m_active == selected.m_record
                           : m_active == selected.m_record;
  if (!current)
    return {};
  return Pin(selected.m_record, selected.m_route);
}

VulkanRuntimeExecutionAuthority::GraphLifetimePin
VulkanRuntimeExecutionAuthority::PinGraphForRecord(
    const RecordHandle& record, const VulkanRuntimeVideoGraph* expectedGraph) noexcept
{
  if (!record || !record->Runtime())
    return {};
  auto runtime = record->m_runtime;
  auto* const graph = runtime->AcquireVideoGraphStoragePin(expectedGraph);
  if (!graph)
    return {};
  return GraphLifetimePin{std::move(runtime), graph};
}

VulkanRuntimeExecutionAuthority::GraphLifetimePin
VulkanRuntimeExecutionAuthority::AcquireGraphLifetimePin(
    const Lease& selected, const VulkanRuntimeVideoGraph* expectedGraph) const noexcept
{
  if (!selected.m_record)
    return {};
  std::lock_guard lock(m_mutex);
  const bool current = selected.m_route == Route::STAGED_CANDIDATE
                           ? m_candidate == selected.m_record || m_active == selected.m_record
                           : m_active == selected.m_record;
  if (!current)
    return {};
  return PinGraphForRecord(selected.m_record, expectedGraph);
}

void VulkanRuntimeExecutionAuthority::ReleaseGraphLifetimePin(
    std::shared_ptr<VulkanRuntimeBundle> runtime) noexcept
{
  if (runtime)
    runtime->ReleaseVideoGraphStoragePin();
}

VulkanRuntimeExecutionAuthority::Lease VulkanRuntimeExecutionAuthority::AcquireForOutput(
    const KODI::VIDEO::VideoOutputColorState& output) const noexcept
{
  std::lock_guard lock(m_mutex);
  if (m_candidate && MatchesOutput(*m_candidate, output))
    return Pin(m_candidate, Route::STAGED_CANDIDATE);
  if (m_active && MatchesOutput(*m_active, output))
    return Pin(m_active, Route::ACTIVE);
  return {};
}

VulkanRuntimeExecutionAuthority::Lease
VulkanRuntimeExecutionAuthority::AcquireExecutableForOutput(
    const KODI::VIDEO::VideoOutputColorState& output) const noexcept
{
  std::lock_guard lock(m_mutex);
  if (m_candidate && MatchesOutput(*m_candidate, output) && IsExecutable(m_candidate))
    return Pin(m_candidate, Route::STAGED_CANDIDATE);
  if (m_active && MatchesOutput(*m_active, output) && IsExecutable(m_active))
    return Pin(m_active, Route::ACTIVE);
  return {};
}

VulkanRuntimeExecutionAuthority::Lease VulkanRuntimeExecutionAuthority::AcquireExecutable()
    const noexcept
{
  std::lock_guard lock(m_mutex);
  if (m_active && IsExecutable(m_active))
    return Pin(m_active, Route::ACTIVE);
  if (m_candidate && IsExecutable(m_candidate))
    return Pin(m_candidate, Route::STAGED_CANDIDATE);
  return {};
}

VulkanRuntimeExecutionAuthority::ExecutionObservation
VulkanRuntimeExecutionAuthority::ObserveExecution() const noexcept
{
  std::lock_guard lock(m_mutex);
  return {ObserveRecord(m_active, Route::ACTIVE),
          ObserveRecord(m_candidate, Route::STAGED_CANDIDATE)};
}

VulkanRuntimeExecutionAuthority::ExecutionObservation
VulkanRuntimeExecutionAuthority::ObserveExecutionForOutput(
    const KODI::VIDEO::VideoOutputColorState& output) const noexcept
{
  std::lock_guard lock(m_mutex);
  return {ObserveRecord(m_active, Route::ACTIVE, &output),
          ObserveRecord(m_candidate, Route::STAGED_CANDIDATE, &output)};
}

VulkanRuntimeExecutionAuthority::Lease VulkanRuntimeExecutionAuthority::AcquireActive() const noexcept
{
  std::lock_guard lock(m_mutex);
  if (!m_active || !m_active->Runtime())
    return {};
  return Pin(m_active, Route::ACTIVE);
}

VulkanRuntimeExecutionAuthority::Lease
VulkanRuntimeExecutionAuthority::AcquireCandidate() const noexcept
{
  std::lock_guard lock(m_mutex);
  if (!m_candidate || !m_candidate->Runtime())
    return {};
  return Pin(m_candidate, Route::STAGED_CANDIDATE);
}

bool VulkanRuntimeExecutionAuthority::IsCurrent(
    const Lease& lease, const KODI::VIDEO::VideoOutputColorState& output) const noexcept
{
  if (!lease.m_record || !lease.m_record->Runtime() ||
      !lease.m_record->OwnerIdentity().IsValid() ||
      lease.m_record->RuntimeGeneration() == 0 || !lease.m_record->ExecutionContext().IsValid() ||
      !MatchesOutput(*lease.m_record, output))
    return false;

  std::lock_guard lock(m_mutex);
  if (lease.m_route == Route::STAGED_CANDIDATE)
    return m_candidate == lease.m_record || m_active == lease.m_record;
  return m_active == lease.m_record;
}

VulkanRuntimeExecutionAuthority::ExecutionBlockReason
VulkanRuntimeExecutionAuthority::ExecutionBlockReasonFor(const RecordHandle& record) noexcept
{
  auto* const runtime = record ? record->Runtime() : nullptr;
  if (!runtime)
    return ExecutionBlockReason::RUNTIME_UNAVAILABLE;

  auto graphPin = PinGraphForRecord(record);
  auto* const graph = graphPin.Graph();
  if (!graph)
    return ExecutionBlockReason::VIDEO_GRAPH_UNAVAILABLE;

  const auto runtimeValidity = graph->RuntimeValidityToken();
  if (!runtimeValidity || !runtimeValidity->load(std::memory_order_acquire))
    return ExecutionBlockReason::RUNTIME_INVALID;

  if (graph->AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE)
    return ExecutionBlockReason::ATTACHMENT_INACTIVE;

  if (!graph->IsAcceptingNewWork())
    return ExecutionBlockReason::ADMISSION_CLOSED;

  return ExecutionBlockReason::NONE;
}

VulkanRuntimeExecutionAuthority::RouteExecutionObservation
VulkanRuntimeExecutionAuthority::ObserveRecord(
    const RecordHandle& record,
    Route route,
    const KODI::VIDEO::VideoOutputColorState* requestedOutput) noexcept
{
  RouteExecutionObservation observation;
  observation.route = route;

  if (!record)
    return observation;

  observation.published = true;
  observation.owner = record->OwnerIdentity();
  observation.runtimeGeneration = record->RuntimeGeneration();
  observation.authorityGeneration = record->AuthorityGeneration();
  observation.hasOutputPolicy = record->HasOutputPolicy();
  observation.outputEncoding = record->OutputEncoding();
  observation.outputPrimaries = record->OutputPrimaries();
  observation.matchesRequestedOutput =
      requestedOutput && MatchesOutput(*record, *requestedOutput);

  auto graphPin = PinGraphForRecord(record);
  auto* const graph = graphPin.Graph();
  observation.graphIdentity = reinterpret_cast<uintptr_t>(graph);

  if (graph)
  {
    const auto runtimeValidity = graph->RuntimeValidityToken();
    observation.runtimeValid =
        runtimeValidity && runtimeValidity->load(std::memory_order_acquire);
    observation.attachmentActive =
        graph->AttachmentState() == VulkanVideoGraphAttachmentState::ACTIVE;
    observation.accepting = graph->IsAcceptingNewWork();
  }

  if (!record->Runtime())
    observation.blockReason = ExecutionBlockReason::RUNTIME_UNAVAILABLE;
  else if (!graph)
    observation.blockReason = ExecutionBlockReason::VIDEO_GRAPH_UNAVAILABLE;
  else if (!observation.runtimeValid)
    observation.blockReason = ExecutionBlockReason::RUNTIME_INVALID;
  else if (!observation.attachmentActive)
    observation.blockReason = ExecutionBlockReason::ATTACHMENT_INACTIVE;
  else if (!observation.accepting)
    observation.blockReason = ExecutionBlockReason::ADMISSION_CLOSED;
  else
    observation.blockReason = ExecutionBlockReason::NONE;
  observation.executable = observation.blockReason == ExecutionBlockReason::NONE;
  return observation;
}

bool VulkanRuntimeExecutionAuthority::IsExecutable(const RecordHandle& record) noexcept
{
  return ExecutionBlockReasonFor(record) == ExecutionBlockReason::NONE;
}

bool VulkanRuntimeExecutionAuthority::MatchesOutput(
    const Record& record,
    const KODI::VIDEO::VideoOutputColorState& output) noexcept
{
  using namespace KODI::VIDEO;
  if (!IsVideoColorOutputStateValid(output) || !record.HasOutputPolicy() ||
      output.renderTarget.mode != VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT)
    return false;

  switch (output.encoding)
  {
    case OutputEncoding::SDR_BT709:
      return output.mode == VideoOutputMode::SDR &&
             record.OutputEncoding() == OutputSurfaceEncoding::SDR &&
             record.OutputPrimaries() == OutputColorPrimaries::BT709;
    case OutputEncoding::PQ_BT2020:
      return output.mode == VideoOutputMode::HDR_PQ &&
             record.OutputEncoding() == OutputSurfaceEncoding::PQ &&
             record.OutputPrimaries() == OutputColorPrimaries::BT2020;
    case OutputEncoding::HLG_BT2020:
    case OutputEncoding::NATIVE_DOLBY_VISION:
    case OutputEncoding::INVALID:
      return false;
  }
  return false;
}
} // namespace KODI::RENDERING::VULKAN

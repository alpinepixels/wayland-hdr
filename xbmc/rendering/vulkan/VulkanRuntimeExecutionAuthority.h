#pragma once

#include "cores/VideoPlayer/VideoColorPolicy.h"
#include "rendering/GraphicsExecutionContext.h"
#include "cores/VideoPlayer/VideoOutputSemanticTypes.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>

namespace KODI::RENDERING::VULKAN
{
class VulkanRuntimeBundle;
class VulkanRuntimeFoundation;
class VulkanVideoRenderer;
class VulkanRuntimeVideoGraph;
namespace TEST
{
class VulkanRuntimeExecutionAuthorityTestAccess;
}

//! Candidate-scoped authority for video execution. It deliberately does not
//! define presentation currentness: the active record remains the runtime that
//! owns the currently published presentation until the generation controller
//! commits an activation transaction.
class VulkanRuntimeExecutionAuthority final
{
public:
  enum class Route
  {
    ACTIVE,
    STAGED_CANDIDATE,
  };

  enum class ExecutionBlockReason
  {
    NONE,
    NO_PUBLISHED_RECORD,
    RUNTIME_UNAVAILABLE,
    VIDEO_GRAPH_UNAVAILABLE,
    RUNTIME_INVALID,
    ATTACHMENT_INACTIVE,
    ADMISSION_CLOSED,
  };

  struct RouteExecutionObservation
  {
    Route route{Route::ACTIVE};
    bool published{};
    bool executable{};
    ExecutionBlockReason blockReason{ExecutionBlockReason::NO_PUBLISHED_RECORD};
    KODI::VIDEO::OutputOwnerInstanceIdentity owner;
    uint64_t runtimeGeneration{};
    uint64_t authorityGeneration{};
    uintptr_t graphIdentity{};
    bool runtimeValid{};
    bool attachmentActive{};
    bool accepting{};
    bool hasOutputPolicy{};
    KODI::VIDEO::OutputSurfaceEncoding outputEncoding{KODI::VIDEO::OutputSurfaceEncoding::SDR};
    KODI::VIDEO::OutputColorPrimaries outputPrimaries{KODI::VIDEO::OutputColorPrimaries::BT709};
    bool matchesRequestedOutput{};
  };

  struct ExecutionObservation
  {
    RouteExecutionObservation active;
    RouteExecutionObservation candidate;
  };

  class Lease;

  class Record final
  {
  public:
    Record(const Record&) = delete;
    Record& operator=(const Record&) = delete;

    [[nodiscard]] VulkanRuntimeBundle* Runtime() const noexcept { return m_runtime.get(); }
    [[nodiscard]] uint64_t RuntimeGeneration() const noexcept { return m_runtimeGeneration; }
    [[nodiscard]] uint64_t AuthorityGeneration() const noexcept { return m_authorityGeneration; }
    [[nodiscard]] KODI::VIDEO::OutputOwnerInstanceIdentity OwnerIdentity() const noexcept
    {
      return m_owner;
    }
    [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
    {
      return m_executionContext;
    }
    [[nodiscard]] KODI::VIDEO::OutputSurfaceEncoding OutputEncoding() const noexcept
    {
      return m_outputEncoding;
    }
    [[nodiscard]] KODI::VIDEO::OutputColorPrimaries OutputPrimaries() const noexcept
    {
      return m_outputPrimaries;
    }
    [[nodiscard]] bool HasOutputPolicy() const noexcept { return m_outputPolicyValid; }
    [[nodiscard]] uint64_t OutstandingLeases() const noexcept
    {
      return m_leaseCount.load(std::memory_order_acquire);
    }

  private:
    friend class VulkanRuntimeExecutionAuthority;
    friend class Lease;
    explicit Record(std::shared_ptr<VulkanRuntimeBundle> runtime,
                    uint64_t authorityGeneration) noexcept;

    std::shared_ptr<VulkanRuntimeBundle> m_runtime;
    KODI::VIDEO::OutputOwnerInstanceIdentity m_owner;
    uint64_t m_runtimeGeneration{};
    uint64_t m_authorityGeneration{};
    GraphicsExecutionContextIdentity m_executionContext;
    KODI::VIDEO::OutputSurfaceEncoding m_outputEncoding{
        KODI::VIDEO::OutputSurfaceEncoding::SDR};
    KODI::VIDEO::OutputColorPrimaries m_outputPrimaries{
        KODI::VIDEO::OutputColorPrimaries::BT709};
    bool m_outputPolicyValid{};
    std::atomic<uint64_t> m_leaseCount{};
  };

  using RecordHandle = std::shared_ptr<Record>;

  class Lease final
  {
  public:
    Lease() = default;
    ~Lease();
    Lease(const Lease&) = delete;
    Lease& operator=(const Lease&) = delete;
    Lease(Lease&& other) noexcept;
    Lease& operator=(Lease&& other) noexcept;

    [[nodiscard]] explicit operator bool() const noexcept { return m_record != nullptr; }
    [[nodiscard]] VulkanRuntimeBundle* Runtime() const noexcept
    {
      return m_record ? m_record->Runtime() : nullptr;
    }
    [[nodiscard]] const RecordHandle& Identity() const noexcept { return m_record; }
    [[nodiscard]] Route SelectedRoute() const noexcept { return m_route; }
    [[nodiscard]] uint64_t RuntimeGeneration() const noexcept
    {
      return m_record ? m_record->RuntimeGeneration() : 0;
    }
    [[nodiscard]] uint64_t AuthorityGeneration() const noexcept
    {
      return m_record ? m_record->AuthorityGeneration() : 0;
    }

  private:
    friend class VulkanRuntimeExecutionAuthority;
    Lease(RecordHandle record, Route route) noexcept : m_record(std::move(record)), m_route(route) {}
    void Release() noexcept;

    RecordHandle m_record;
    Route m_route{Route::ACTIVE};
  };

  //! Scoped protection for the exact graph storage owned by the retained runtime record.
  //! It is independent of execution Lease accounting and never represents GPU completion.
  class GraphLifetimePin final
  {
  public:
    GraphLifetimePin() = default;
    ~GraphLifetimePin();
    GraphLifetimePin(const GraphLifetimePin&) = delete;
    GraphLifetimePin& operator=(const GraphLifetimePin&) = delete;
    GraphLifetimePin(GraphLifetimePin&& other) noexcept;
    GraphLifetimePin& operator=(GraphLifetimePin&& other) noexcept;

    [[nodiscard]] explicit operator bool() const noexcept
    {
      return m_runtime != nullptr && m_graph != nullptr;
    }
    [[nodiscard]] VulkanRuntimeVideoGraph* Graph() const noexcept { return m_graph; }

  private:
    friend class VulkanRuntimeExecutionAuthority;
    GraphLifetimePin(std::shared_ptr<VulkanRuntimeBundle> runtime,
                     VulkanRuntimeVideoGraph* graph) noexcept
      : m_runtime(std::move(runtime)), m_graph(graph)
    {
    }
    void Release() noexcept;

    // Keep the runtime alive until ReleaseVideoGraphStoragePin() has completed.
    std::shared_ptr<VulkanRuntimeBundle> m_runtime;
    VulkanRuntimeVideoGraph* m_graph{};
  };

  VulkanRuntimeExecutionAuthority() = default;
  VulkanRuntimeExecutionAuthority(const VulkanRuntimeExecutionAuthority&) = delete;
  VulkanRuntimeExecutionAuthority& operator=(const VulkanRuntimeExecutionAuthority&) = delete;

  [[nodiscard]] RecordHandle CreateRecord(
      const std::shared_ptr<VulkanRuntimeBundle>& runtime) noexcept;
  void PublishActive(RecordHandle record, const char* reason = "UNSPECIFIED_CALLER") noexcept;
  void PublishActiveAndClearCandidate(RecordHandle record,
                                     const char* reason = "UNSPECIFIED_CALLER") noexcept;
  //! Atomically changes execution selection only when the exact expected record is still active.
  //! This does not imply physical presentation ownership.
  [[nodiscard]] bool ReplaceActive(RecordHandle expected,
                                   RecordHandle replacement,
                                   const char* reason = "UNSPECIFIED_CALLER") noexcept;
  //! Atomically selects the controller-validated candidate only while the exact predecessor
  //! remains active and no different candidate record is published. GUI-only candidates may not
  //! occupy the execution authority's separate candidate slot. This does not imply physical
  //! presentation ownership.
  [[nodiscard]] bool HandoffActiveToCandidate(RecordHandle expectedActive,
                                              RecordHandle expectedCandidate,
                                              const char* reason = "UNSPECIFIED_CALLER") noexcept;
  void PublishCandidate(RecordHandle record, const char* reason = "UNSPECIFIED_CALLER") noexcept;
  void ClearActive(const RecordHandle& expected,
                   const char* reason = "UNSPECIFIED_CALLER") noexcept;
  void ClearCandidate(const RecordHandle& expected,
                      const char* reason = "UNSPECIFIED_CALLER") noexcept;
  void ClearAll(const char* reason = "UNSPECIFIED_CALLER") noexcept;
  //! Owner-thread only. Planning facts from the exact retired graph are usable only while
  //! its shared Foundation remains current. They cannot be converted into an execution lease.
  void PublishProspectiveColorCapabilities(
      const std::shared_ptr<VulkanRuntimeFoundation>& foundation,
      KODI::VIDEO::RendererColorCapabilities capabilities,
      const std::optional<GraphicsPhysicalDeviceIdentity>& observedDevice = std::nullopt) noexcept;
  void ClearProspectiveColorCapabilities() noexcept;
  void ValidateProspectiveColorCapabilities(
      const std::optional<GraphicsPhysicalDeviceIdentity>& observedDevice) noexcept;
  [[nodiscard]] std::optional<KODI::VIDEO::RendererColorCapabilities>
  ProspectiveColorCapabilities() const noexcept;

  //! Applies one exact source lifetime to the currently selected active/candidate graphs while
  //! execution selection is held stable. This changes no work-ticket or presentation authority.
  void SetCanonicalSourceLifetimeAuthority(
      ::VideoSourceLifetimeIdentity lifetime) noexcept;

  [[nodiscard]] Lease AcquireForOutput(
      const KODI::VIDEO::VideoOutputColorState& output) const noexcept;
  //! Resolves an output to a record that is both policy-matching and currently
  //! executable. Unlike AcquireForOutput(), this is an execution grant rather
  //! than a lifetime/identity pin.
  [[nodiscard]] Lease AcquireExecutableForOutput(
      const KODI::VIDEO::VideoOutputColorState& output) const noexcept;
  //! Returns one currently executable record for renderer-wide capacity observation.
  //! Presentation-active execution remains preferred so a staged candidate cannot
  //! hide a still-usable predecessor.
  [[nodiscard]] Lease AcquireExecutable() const noexcept;
  [[nodiscard]] ExecutionObservation ObserveExecution() const noexcept;
  [[nodiscard]] Lease AcquireActive() const noexcept;
  [[nodiscard]] Lease AcquireCandidate() const noexcept;
  [[nodiscard]] ExecutionObservation ObserveExecutionForOutput(
      const KODI::VIDEO::VideoOutputColorState& output) const noexcept;
  [[nodiscard]] bool IsCurrent(
      const Lease& lease,
      const KODI::VIDEO::VideoOutputColorState& output) const noexcept;

private:
  friend class TEST::VulkanRuntimeExecutionAuthorityTestAccess;
  friend class VulkanVideoRenderer;

  [[nodiscard]] static ExecutionBlockReason ExecutionBlockReasonFor(
      const RecordHandle& record) noexcept;
  [[nodiscard]] static RouteExecutionObservation ObserveRecord(
      const RecordHandle& record,
      Route route,
      const KODI::VIDEO::VideoOutputColorState* requestedOutput = nullptr) noexcept;
  [[nodiscard]] static bool IsExecutable(const RecordHandle& record) noexcept;
  [[nodiscard]] static bool MatchesOutput(
      const Record& record,
      const KODI::VIDEO::VideoOutputColorState& output) noexcept;
  [[nodiscard]] static Lease Pin(RecordHandle record, Route route) noexcept;
  [[nodiscard]] Lease DuplicateLease(const Lease& selected) const noexcept;
  [[nodiscard]] GraphLifetimePin AcquireGraphLifetimePin(
      const Lease& selected,
      const VulkanRuntimeVideoGraph* expectedGraph = nullptr) const noexcept;
  [[nodiscard]] static GraphLifetimePin PinGraphForRecord(
      const RecordHandle& record,
      const VulkanRuntimeVideoGraph* expectedGraph = nullptr) noexcept;
  static void ReleaseGraphLifetimePin(
      std::shared_ptr<VulkanRuntimeBundle> runtime) noexcept;

  mutable std::mutex m_mutex;
  RecordHandle m_active;
  RecordHandle m_candidate;
  struct ProspectiveColorEvidence
  {
    std::weak_ptr<VulkanRuntimeFoundation> foundation;
    GraphicsExecutionContextIdentity context;
    KODI::VIDEO::RendererColorCapabilities capabilities;
  };
  std::optional<ProspectiveColorEvidence> m_prospectiveColorEvidence;
  uint64_t m_nextAuthorityGeneration{1};
};
} // namespace KODI::RENDERING::VULKAN

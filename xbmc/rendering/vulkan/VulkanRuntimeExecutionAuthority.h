#pragma once

#include "cores/VideoPlayer/VideoColorPolicy.h"
#include "rendering/GraphicsExecutionContext.h"
#include "cores/VideoPlayer/VideoOutputSemanticTypes.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>

namespace KODI::RENDERING::VULKAN
{
class VulkanRuntimeBundle;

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

  VulkanRuntimeExecutionAuthority() = default;
  VulkanRuntimeExecutionAuthority(const VulkanRuntimeExecutionAuthority&) = delete;
  VulkanRuntimeExecutionAuthority& operator=(const VulkanRuntimeExecutionAuthority&) = delete;

  [[nodiscard]] RecordHandle CreateRecord(
      const std::shared_ptr<VulkanRuntimeBundle>& runtime) noexcept;
  void PublishActive(RecordHandle record) noexcept;
  void PublishActiveAndClearCandidate(RecordHandle record) noexcept;
  void PublishCandidate(RecordHandle record) noexcept;
  void ClearActive(const RecordHandle& expected) noexcept;
  void ClearCandidate(const RecordHandle& expected) noexcept;
  void ClearAll() noexcept;

  [[nodiscard]] Lease AcquireForOutput(
      const KODI::VIDEO::VideoOutputColorState& output) const noexcept;
  [[nodiscard]] Lease AcquireActive() const noexcept;
  [[nodiscard]] Lease AcquireCandidate() const noexcept;
  [[nodiscard]] bool IsCurrent(
      const Lease& lease,
      const KODI::VIDEO::VideoOutputColorState& output) const noexcept;

private:
  [[nodiscard]] static bool MatchesOutput(
      const Record& record,
      const KODI::VIDEO::VideoOutputColorState& output) noexcept;
  [[nodiscard]] static Lease Pin(RecordHandle record, Route route) noexcept;

  mutable std::mutex m_mutex;
  RecordHandle m_active;
  RecordHandle m_candidate;
  uint64_t m_nextAuthorityGeneration{1};
};
} // namespace KODI::RENDERING::VULKAN

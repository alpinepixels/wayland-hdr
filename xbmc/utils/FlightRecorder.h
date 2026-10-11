#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <optional>

namespace KODI::UTILS
{
void InitializeFlightRecorder() noexcept;
[[nodiscard]] bool FlightRecorderIsEnabled() noexcept;
enum class FlightComponent : uint16_t
{
  RENDER_MANAGER = 1,
  VIDEO_RENDERER = 2,
  LIBPLACEBO = 3,
  VULKAN_COMMAND = 4,
  VULKAN_OUTPUT = 5,
  WAYLAND_PRESENT = 6,
  VIDEO_OUTPUT_AUTHORITY = 7,
  AUDIO_CLOCK = 8,
  RUNTIME = 9,
  DECODER = 10,
  OUTPUT_SLOT = 11,
  OUTPUT_ENVIRONMENT = 12,
  COMPOSITION = 13,
  PLAYBACK_CONTROL = 14,
  VIDEO_PRODUCER = 15,
};
enum class FlightEvent : uint16_t
{
  ADMIT = 1,
  SELECT = 2,
  SUBMIT = 3,
  COMPLETE = 4,
  REJECT = 5,
  DEFER = 6,
  SUPERSEDE = 7,
  REVOKE = 8,
  TRANSFER = 9,
  RETIRE = 10,
  FREE = 11,
  STATE = 12,
  SPAN_BEGIN = 13,
  SPAN_END = 14,
};

// Stable diagnostic stage identifiers for the synchronous Vulkan Video producer path.
// These are observations only; they grant no execution or completion authority.
enum class FlightVideoStage : uint16_t
{
  RENDERER_LOGGING_TOTAL = 100,
  RENDERER_PENDING_RECONCILE = 1,
  RENDERER_GRAPH_SUBMIT = 2,
  GRAPH_ADMISSION = 3,
  PRODUCER_SLOT_STAGE = 4,
  IMPORT_ADMISSION = 5,
  DECODED_FRAME_IMPORT = 6,
  IMPORTED_RESOURCE_ATTACH = 7,
  TARGET_RECLAIM_AND_RESERVE = 8,
  TARGET_REALIZE = 9,
  TIMELINE_SEMAPHORE_CREATE = 10,
  LIBPLACEBO_RENDERER_CREATE = 11,
  EXECUTOR_PRIMARY = 12,
  EXECUTOR_SOURCE_TARGET_PARAMS = 13,
  EXECUTOR_BACKEND_LEASE = 14,
  EXECUTOR_WORK_COMPLETION_RESERVATION = 15,
  RENDER_MUTEX_WAIT = 16,
  RENDER_PEAK_STATE_PREPARE = 17,
  LIBPLACEBO_EXECUTION_PREPARE = 18,
  PL_RENDER_IMAGE = 19,
  LIBPLACEBO_EXECUTION_FINALIZE = 20,
  PL_GPU_FLUSH = 21,
  TARGET_HOLD_AFTER_FLUSH = 22,
  TARGET_RECONCILE_AND_RECLAIM = 23,
  PQ_GRAPH_EXECUTE = 24,
  PQ_EXECUTOR_EXECUTE = 25,
  PQ_COMMAND_RECORD = 26,
  PQ_VULKAN_QUEUE_SUBMIT = 27,
  PRODUCER_EXECUTE_PRODUCTION = 28,
  LIBPLACEBO_RENDERER_DESTROY = 29,
  TIMELINE_SEMAPHORE_DESTROY = 30,
  LIBPLACEBO_SIGNAL_BOUND = 31,
  PRODUCER_COMPLETION_POLL = 32,
  PRODUCER_TARGET_RECLAIM = 33,
  GRAPH_COMPLETION_RECONCILE = 34,
  LIBPLACEBO_WORK_SIGNAL_BINDING = 35,
  LIBPLACEBO_RENDERER_REUSE = 36,
  VULKAN_QUEUE_LOCK_ATTEMPT = 90,
  VULKAN_QUEUE_LOCK_ACQUIRED = 91,
  VULKAN_QUEUE_LOCK_RELEASED = 92,
  VULKAN_QUEUE_MUTEX_WAIT_BEGIN = 93,
  VULKAN_QUEUE_MUTEX_WAIT_END = 94,
};

// Facts for VIDEO_PRODUCER events: source epoch/sequence/timeline, ticket
// authority/value, renderer slot index/generation, renderer execution generation,
// runtime generation, graphics execution-context generation, target generation,
// and work generation (in that order).
struct FlightVideoWorkIdentity
{
  uint64_t sourceEpoch{};
  uint64_t sourceSequence{};
  uint64_t timelineGeneration{};
  uint64_t ticketAuthorityGeneration{};
  uint64_t ticketValue{};
  uint64_t slotIndex{};
  uint64_t slotGeneration{};
  uint64_t rendererExecutionGeneration{};
  uint64_t runtimeGeneration{};
  uint64_t executionContextGeneration{};
  uint64_t targetGeneration{};
  uint64_t workGeneration{};

  [[nodiscard]] std::array<uint64_t, 12> Facts() const noexcept
  {
    return {sourceEpoch, sourceSequence, timelineGeneration, ticketAuthorityGeneration,
            ticketValue, slotIndex, slotGeneration, rendererExecutionGeneration,
            runtimeGeneration, executionContextGeneration, targetGeneration, workGeneration};
  }
};

// The exact bounded-index/loss accounting used by the recorder, exposed as a tiny value
// contract so its overflow and event identity guarantees can be tested without enabling I/O.
class FlightRecorderBudget
{
public:
  void Configure(uint64_t capacity) noexcept
  {
    m_capacity = capacity;
    m_next.store(0, std::memory_order_relaxed);
    m_dropped.store(0, std::memory_order_relaxed);
  }
  [[nodiscard]] uint64_t Next() noexcept { return m_next.fetch_add(1, std::memory_order_relaxed); }
  [[nodiscard]] static bool SlotFor(uint64_t sequence, uint64_t capacity, uint64_t& slot) noexcept
  {
    if (capacity == 0)
      return false;
    const uint64_t head = std::max<uint64_t>(1, capacity / 2);
    if (sequence < head)
    {
      slot = sequence;
      return true;
    }
    const uint64_t tail = capacity - head;
    if (tail == 0)
      return false;
    slot = head + (sequence - head) % tail;
    return true;
  }
  [[nodiscard]] bool Reserve(uint64_t& index) noexcept
  {
    index = Next();
    if (index < m_capacity)
      return true;
    m_dropped.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  [[nodiscard]] uint64_t Reserved() const noexcept
  {
    return m_next.load(std::memory_order_acquire);
  }
  [[nodiscard]] uint64_t Dropped() const noexcept
  {
    return m_dropped.load(std::memory_order_relaxed);
  }

private:
  uint64_t m_capacity{};
  std::atomic<uint64_t> m_next{0};
  std::atomic<uint64_t> m_dropped{0};
};

// Fixed numeric fact tuple, interpreted at each call site and documented alongside its source.
void RecordFlightEvent(FlightComponent component,
                       FlightEvent event,
                       uint16_t result,
                       uint16_t reason,
                       const std::array<uint64_t, 12>& facts = {}) noexcept;

class FlightVideoSpan
{
public:
  FlightVideoSpan(FlightVideoStage stage, FlightVideoWorkIdentity identity) noexcept;
  FlightVideoSpan(FlightVideoStage stage,
                  std::optional<FlightVideoWorkIdentity> identity) noexcept;
  ~FlightVideoSpan();
  FlightVideoSpan(const FlightVideoSpan&) = delete;
  FlightVideoSpan& operator=(const FlightVideoSpan&) = delete;

  void SetResult(uint16_t result) noexcept { m_result = result; }
  void Finish() noexcept;
  void SetRendererSlot(uint64_t index, uint64_t generation) noexcept
  {
    m_identity.slotIndex = index;
    m_identity.slotGeneration = generation;
  }
  void SetTargetGeneration(uint64_t value) noexcept { m_identity.targetGeneration = value; }
  void SetWorkGeneration(uint64_t value) noexcept { m_identity.workGeneration = value; }

private:
  FlightVideoStage m_stage;
  FlightVideoWorkIdentity m_identity;
  uint16_t m_result{};
  bool m_active{};
};

class FlightVideoTraceScope
{
public:
  explicit FlightVideoTraceScope(FlightVideoWorkIdentity identity) noexcept;
  ~FlightVideoTraceScope();
  FlightVideoTraceScope(const FlightVideoTraceScope&) = delete;
  FlightVideoTraceScope& operator=(const FlightVideoTraceScope&) = delete;

private:
  friend void RecordFlightVideoLogDuration(uint64_t durationNs) noexcept;
  FlightVideoWorkIdentity m_identity;
  FlightVideoTraceScope* m_previous{};
  uint64_t m_logDurationNs{};
  uint32_t m_logCount{};
  bool m_active{};
};

[[nodiscard]] bool HasFlightVideoTraceScope() noexcept;
void RecordFlightVideoLogDuration(uint64_t durationNs) noexcept;
[[nodiscard]] uint64_t FlightRecorderMonotonicNowNs() noexcept;
} // namespace KODI::UTILS

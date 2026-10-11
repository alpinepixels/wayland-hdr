#include "FlightRecorder.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#if defined(__unix__) || defined(__APPLE__)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace KODI::UTILS
{
namespace
{
struct EventRecord
{
  uint64_t sequence, monotonicNs, thread;
  uint16_t component, event, result, reason;
  std::array<uint64_t, 12> facts;
  // UINT64_MAX is empty; odd is a writer claim; even stamps are committed.
  std::atomic<uint64_t> stamp{UINT64_MAX};
};
struct DurableHeader
{
  char magic[8];
  uint32_t version{};
  uint32_t recordBytes{};
  uint64_t capacity{};
  uint64_t session{};
  std::atomic<uint64_t> attempted{0};
};
static_assert(sizeof(EventRecord) == 136);
static_assert(sizeof(DurableHeader) == 40);
struct Recorder
{
  std::once_flag initOnce;
  std::unique_ptr<EventRecord[]> fallbackRecords;
  EventRecord* records{};
  DurableHeader* durableHeader{};
  std::atomic<uint64_t> fallbackAttempted{0};
  uint64_t capacity{}, session{};
  std::string path;
  bool enabled{};
#if defined(__unix__) || defined(__APPLE__)
  int durableFd{-1};
  void* durableMapping{MAP_FAILED};
  size_t durableMappingBytes{};
#endif
};
Recorder& State()
{
  static Recorder recorder;
  return recorder;
}
thread_local FlightVideoTraceScope* g_activeVideoTraceScope{};
uint64_t MonotonicNs() noexcept
{
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   std::chrono::steady_clock::now().time_since_epoch())
                                   .count());
}
void WriteAtExit() noexcept
{
  auto& state = State();
  if (!state.enabled || state.path.empty())
    return;
  FILE* file = std::fopen(state.path.c_str(), "wb");
  if (!file)
    return;
  uint64_t recorded{};
  for (uint64_t i = 0; i < state.capacity; ++i)
  {
    const uint64_t stamp = state.records[i].stamp.load(std::memory_order_acquire);
    recorded += stamp != UINT64_MAX && (stamp & 1) == 0;
  }
  const uint64_t attempted = state.durableHeader
                                 ? state.durableHeader->attempted.load(std::memory_order_acquire)
                                 : state.fallbackAttempted.load(std::memory_order_acquire);
  std::fprintf(
      file,
      "{\"schema\":1,\"session\":%llu,\"capacity\":%llu,\"recorded\":%llu,\"dropped\":%llu}\n",
      static_cast<unsigned long long>(state.session),
      static_cast<unsigned long long>(state.capacity), static_cast<unsigned long long>(recorded),
      static_cast<unsigned long long>(attempted - recorded));
  for (uint64_t i = 0; i < state.capacity; ++i)
  {
    const auto& e = state.records[i];
    const uint64_t stamp = e.stamp.load(std::memory_order_acquire);
    if (stamp == UINT64_MAX || (stamp & 1) != 0)
      continue;
    std::fprintf(
        file,
        "{\"seq\":%llu,\"mono_ns\":%llu,\"thread\":%llu,\"component\":%u,\"event\":%u,\"result\":%"
        "u,\"reason\":%u,\"facts\":[%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu]}"
        "\n",
        static_cast<unsigned long long>(e.sequence), static_cast<unsigned long long>(e.monotonicNs),
        static_cast<unsigned long long>(e.thread), e.component, e.event, e.result, e.reason,
        static_cast<unsigned long long>(e.facts[0]), static_cast<unsigned long long>(e.facts[1]),
        static_cast<unsigned long long>(e.facts[2]), static_cast<unsigned long long>(e.facts[3]),
        static_cast<unsigned long long>(e.facts[4]), static_cast<unsigned long long>(e.facts[5]),
        static_cast<unsigned long long>(e.facts[6]), static_cast<unsigned long long>(e.facts[7]),
        static_cast<unsigned long long>(e.facts[8]), static_cast<unsigned long long>(e.facts[9]),
        static_cast<unsigned long long>(e.facts[10]), static_cast<unsigned long long>(e.facts[11]));
  }
  std::fclose(file);
#if defined(__unix__) || defined(__APPLE__)
  if (state.durableMapping != MAP_FAILED)
    munmap(state.durableMapping, state.durableMappingBytes);
  if (state.durableFd >= 0)
    close(state.durableFd);
#endif
}
void Initialize(Recorder& state) noexcept
{
  const char* path = std::getenv("KODI_VULKAN_FLIGHT_RECORDER");
  if (!path || !*path)
    return;
  state.path = path;
  uint64_t capacity = 500'000;
  if (const char* value = std::getenv("KODI_VULKAN_FLIGHT_RECORDER_EVENTS"))
  {
    char* end{};
    errno = 0;
    const auto parsed = std::strtoull(value, &end, 10);
    if (errno == 0 && end != value && *end == '\0' && parsed > 0)
      capacity = parsed;
  }
  capacity = std::min<uint64_t>(capacity, 4'000'000);
  state.capacity = capacity;
  state.session = MonotonicNs() ^ static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&state));
#if defined(__unix__) || defined(__APPLE__)
  const std::string durablePath = state.path + ".flightbin";
  state.durableFd = open(durablePath.c_str(), O_CREAT | O_TRUNC | O_RDWR, 0600);
  if (state.durableFd >= 0)
  {
    state.durableMappingBytes = sizeof(DurableHeader) + capacity * sizeof(EventRecord);
    if (ftruncate(state.durableFd, static_cast<off_t>(state.durableMappingBytes)) == 0)
      state.durableMapping = mmap(nullptr, state.durableMappingBytes, PROT_READ | PROT_WRITE,
                                  MAP_SHARED, state.durableFd, 0);
    if (state.durableMapping != MAP_FAILED)
    {
      state.durableHeader = new (state.durableMapping) DurableHeader;
      std::memcpy(state.durableHeader->magic, "KODIFLT1", 8);
      state.durableHeader->version = 1;
      state.durableHeader->recordBytes = sizeof(EventRecord);
      state.durableHeader->capacity = capacity;
      state.durableHeader->session = state.session;
      state.records = reinterpret_cast<EventRecord*>(static_cast<char*>(state.durableMapping) +
                                                     sizeof(DurableHeader));
      for (uint64_t i = 0; i < capacity; ++i)
        new (&state.records[i]) EventRecord;
      // Persist the format/header before any events can be recorded. Event writes themselves
      // are ordinary shared-mapping stores and never wait for storage on a render thread.
      static_cast<void>(msync(state.durableMapping, sizeof(DurableHeader), MS_SYNC));
    }
    else
    {
      close(state.durableFd);
      state.durableFd = -1;
      static_cast<void>(unlink(durablePath.c_str()));
    }
  }
#endif
  if (!state.records)
  {
    state.fallbackRecords.reset(new (std::nothrow) EventRecord[capacity]);
    state.records = state.fallbackRecords.get();
  }
  if (!state.records)
  {
    state.path.clear();
    return;
  }
  state.enabled = true;
  std::atexit(WriteAtExit);
}
} // namespace

uint64_t FlightRecorderMonotonicNowNs() noexcept
{
  return MonotonicNs();
}

void InitializeFlightRecorder() noexcept
{
  auto& state = State();
  std::call_once(state.initOnce, [&] { Initialize(state); });
}

bool FlightRecorderIsEnabled() noexcept
{
  InitializeFlightRecorder();
  return State().enabled;
}

void RecordFlightEvent(FlightComponent component,
                       FlightEvent event,
                       uint16_t result,
                       uint16_t reason,
                       const std::array<uint64_t, 12>& facts) noexcept
{
  InitializeFlightRecorder();
  auto& state = State();
  if (!state.enabled)
    return;
  const uint64_t index =
      state.durableHeader ? state.durableHeader->attempted.fetch_add(1, std::memory_order_relaxed)
                          : state.fallbackAttempted.fetch_add(1, std::memory_order_relaxed);
  uint64_t slotIndex{};
  if (!FlightRecorderBudget::SlotFor(index, state.capacity, slotIndex))
    return;
  auto& record = state.records[slotIndex];
  uint64_t previousStamp = record.stamp.load(std::memory_order_acquire);
  const uint64_t claimedStamp = index * 2 + 1;
  while (true)
  {
    if (previousStamp != UINT64_MAX &&
        ((previousStamp & 1) != 0 || (previousStamp / 2 - 1) >= index))
      return;
    if (record.stamp.compare_exchange_weak(previousStamp, claimedStamp, std::memory_order_acq_rel,
                                           std::memory_order_acquire))
      break;
  }
  record.sequence = index;
  record.monotonicNs = MonotonicNs();
  record.thread = static_cast<uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
  record.component = static_cast<uint16_t>(component);
  record.event = static_cast<uint16_t>(event);
  record.result = result;
  record.reason = reason;
  record.facts = facts;
  record.stamp.store(index * 2 + 2, std::memory_order_release);
}

FlightVideoSpan::FlightVideoSpan(FlightVideoStage stage,
                                 FlightVideoWorkIdentity identity) noexcept
  : FlightVideoSpan(stage, std::optional<FlightVideoWorkIdentity>{identity})
{
}

FlightVideoSpan::FlightVideoSpan(
    FlightVideoStage stage,
    std::optional<FlightVideoWorkIdentity> identity) noexcept
  : m_stage(stage), m_identity(identity.value_or(FlightVideoWorkIdentity{})),
    m_active(identity.has_value() && FlightRecorderIsEnabled())
{
  if (m_active)
    RecordFlightEvent(FlightComponent::VIDEO_PRODUCER, FlightEvent::SPAN_BEGIN, 0,
                      static_cast<uint16_t>(m_stage), m_identity.Facts());
}

FlightVideoSpan::~FlightVideoSpan()
{
  Finish();
}

void FlightVideoSpan::Finish() noexcept
{
  if (!m_active)
    return;
  RecordFlightEvent(FlightComponent::VIDEO_PRODUCER, FlightEvent::SPAN_END, m_result,
                    static_cast<uint16_t>(m_stage), m_identity.Facts());
  m_active = false;
}

FlightVideoTraceScope::FlightVideoTraceScope(FlightVideoWorkIdentity identity) noexcept
  : m_identity(identity), m_previous(g_activeVideoTraceScope),
    m_active(FlightRecorderIsEnabled())
{
  if (m_active)
    g_activeVideoTraceScope = this;
}

FlightVideoTraceScope::~FlightVideoTraceScope()
{
  if (!m_active)
    return;
  g_activeVideoTraceScope = m_previous;
  if (m_logCount == 0)
    return;

  auto facts = m_identity.Facts();
  // The terminal fact carries the aggregate synchronous formatting/sink duration
  // for this exact source/ticket scope; result carries the saturated call count.
  facts[11] = m_logDurationNs;
  RecordFlightEvent(FlightComponent::VIDEO_PRODUCER, FlightEvent::STATE,
                    static_cast<uint16_t>(std::min<uint32_t>(m_logCount, UINT16_MAX)),
                    static_cast<uint16_t>(FlightVideoStage::RENDERER_LOGGING_TOTAL), facts);
}

bool HasFlightVideoTraceScope() noexcept
{
  return g_activeVideoTraceScope != nullptr;
}

void RecordFlightVideoLogDuration(uint64_t durationNs) noexcept
{
  if (!g_activeVideoTraceScope)
    return;
  g_activeVideoTraceScope->m_logDurationNs += durationNs;
  ++g_activeVideoTraceScope->m_logCount;
}
} // namespace KODI::UTILS

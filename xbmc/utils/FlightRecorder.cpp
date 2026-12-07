#include "FlightRecorder.h"
#include "FlightOwnerCausality.h"
#include "interfaces/python/PythonFlightRecorder.h"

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
  std::atomic<uint64_t> selected{0};
  std::atomic<uint64_t> overwritten{0};
  std::atomic<uint64_t> writeFailures{0};
  std::atomic<uint64_t> filtered{0};
  std::atomic<uint64_t> highestOccupancy{0};
  uint32_t profile{};
  uint32_t reserved{};
};
static_assert(sizeof(EventRecord) == 136);
static_assert(sizeof(DurableHeader) == 80);
struct Recorder
{
  std::once_flag initOnce;
  std::unique_ptr<EventRecord[]> fallbackRecords;
  EventRecord* records{};
  DurableHeader* durableHeader{};
  std::atomic<uint64_t> fallbackSelected{0};
  uint64_t capacity{}, session{};
  std::string path;
  std::string sidecarPath;
  bool sidecarRequired{};
  FlightRecorderProfile profile{FlightRecorderProfile::FULL};
  bool profileValid{true};
  FlightGuiNavigationSnapshotTracker guiNavigationSnapshots;
  std::atomic<uint64_t> overwritten{0};
  std::atomic<uint64_t> writeFailures{0};
  std::atomic<uint64_t> filtered{0};
  std::atomic<uint64_t> highestOccupancy{0};
  bool enabled{};
#if defined(__unix__) || defined(__APPLE__)
  int durableFd{-1};
  void* durableMapping{MAP_FAILED};
  size_t durableMappingBytes{};
#endif
};
struct PerformanceAggregateSlot
{
  // 0=empty, 1=being initialized, 2=published. Duplicate keys can occur only if two threads
  // encounter the same slot while it is being initialized; the offline analyser merges them.
  std::atomic<uint8_t> state{0};
  uint16_t component{};
  uint16_t reason{};
  uint64_t keys[3]{};
  std::array<std::atomic<uint64_t>, 8> values{};
  std::atomic<uint64_t> maximum{0};
};
Recorder& State()
{
  static Recorder recorder;
  return recorder;
}
std::array<PerformanceAggregateSlot, FLIGHT_PERFORMANCE_AGGREGATE_CAPACITY>
    g_performanceAggregates{};
std::atomic<uint64_t> g_performanceAggregateOverflows{0};
std::atomic<uint64_t> g_performanceAggregateSaturations{0};
thread_local FlightVideoTraceScope* g_activeVideoTraceScope{};
thread_local uint64_t g_applicationIterationIdentity{};
thread_local uint64_t g_inputEventIdentity{};
thread_local uint64_t g_keyRepeatOrdinal{};
thread_local uint64_t g_diagnosticOpportunityIdentity{};
std::mutex g_guiNavigationProvenanceMutex;
FlightGuiNavigationProvenance g_guiNavigationProvenance;
struct GuiNavigationSampleState
{
  uint64_t watermark{};
  uint8_t remaining{};
};
thread_local std::array<GuiNavigationSampleState,
                        static_cast<std::size_t>(FlightGuiNavigationTraceStage::COUNT)>
    g_guiNavigationSampleState{};
struct GuiNavigationSnapshotSampleState
{
  FlightGuiNavigationSnapshotIdentity selectedIdentity{};
  uint64_t watermark{};
  uint8_t remaining{};
  bool hasSelectedIdentity{};
};
// Qualification profiles can generate render-loop observations much faster than meaningful
// state changes. Keep only the last observation for each of these fixed diagnostic streams on
// the producing thread. This is diagnostic-only, allocation-free and never serializes producers.
thread_local FlightRecorderTransitionDeduplicator g_qualificationObservationDeduplicator;
thread_local FlightRecorderOwnerTransitionDeduplicator g_videoFrameInputTransferDeduplicator;
thread_local std::array<GuiNavigationSnapshotSampleState,
                        static_cast<std::size_t>(FlightGuiNavigationTraceStage::COUNT)>
    g_guiNavigationSnapshotSampleState{};
std::atomic<uint64_t> g_diagnosticIdentity{1};
uint64_t MonotonicNs() noexcept
{
#if defined(CLOCK_MONOTONIC)
  timespec time{};
  if (clock_gettime(CLOCK_MONOTONIC, &time) == 0)
    return static_cast<uint64_t>(time.tv_sec) * 1000000000ULL + static_cast<uint64_t>(time.tv_nsec);
  return 0;
#else
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   std::chrono::steady_clock::now().time_since_epoch())
                                   .count());
#endif
}

bool SaturatingAdd(std::atomic<uint64_t>& target, uint64_t value) noexcept
{
  uint64_t previous = target.load(std::memory_order_relaxed);
  while (true)
  {
    const bool fits = value <= UINT64_MAX - previous;
    const uint64_t next = fits ? previous + value : UINT64_MAX;
    if (target.compare_exchange_weak(previous, next, std::memory_order_relaxed,
                                     std::memory_order_relaxed))
      return fits;
  }
}

void RaiseMaximum(std::atomic<uint64_t>& target, uint64_t value) noexcept
{
  uint64_t previous = target.load(std::memory_order_relaxed);
  while (previous < value &&
         !target.compare_exchange_weak(previous, value, std::memory_order_relaxed,
                                       std::memory_order_relaxed))
  {
  }
}

uint64_t AggregateHash(FlightComponent component,
                       uint16_t reason,
                       uint64_t key0,
                       uint64_t key1,
                       uint64_t key2) noexcept
{
  uint64_t hash = 14695981039346656037ULL;
  const std::array<uint64_t, 5> values{static_cast<uint16_t>(component), reason,
                                      key0, key1, key2};
  for (uint64_t value : values)
  {
    for (unsigned int i = 0; i < 8; ++i)
    {
      hash ^= static_cast<uint8_t>(value >> (i * 8));
      hash *= 1099511628211ULL;
    }
  }
  return hash % FLIGHT_PERFORMANCE_AGGREGATE_CAPACITY;
}

void FlushPerformanceAggregates() noexcept
{
  auto& recorder = State();
  if (!recorder.enabled ||
      (recorder.profile != FlightRecorderProfile::DATABASE_PERFORMANCE &&
       recorder.profile != FlightRecorderProfile::MEMORY_PERFORMANCE))
    return;

  uint64_t occupied{};
  for (const auto& slot : g_performanceAggregates)
  {
    if (slot.state.load(std::memory_order_acquire) != 2)
      continue;
    ++occupied;
    std::array<uint64_t, 12> facts{};
    facts[0] = slot.keys[0];
    facts[1] = slot.keys[1];
    facts[2] = slot.keys[2];
    for (std::size_t i = 0; i < slot.values.size(); ++i)
      facts[i + 3] = slot.values[i].load(std::memory_order_acquire);
    facts[11] = slot.maximum.load(std::memory_order_acquire);
    RecordFlightEvent(static_cast<FlightComponent>(slot.component), FlightEvent::STATE, 0,
                      slot.reason, facts);
  }

  const auto profile = recorder.profile;
  const auto component = profile == FlightRecorderProfile::DATABASE_PERFORMANCE
                             ? FlightComponent::DATABASE_PERFORMANCE
                             : FlightComponent::MEMORY_PERFORMANCE;
  const uint64_t overflows = g_performanceAggregateOverflows.load(std::memory_order_acquire);
  const uint64_t saturations = g_performanceAggregateSaturations.load(std::memory_order_acquire);
  RecordFlightEvent(component, FlightEvent::STATE, (overflows || saturations) ? 1 : 0,
                    FLIGHT_PERFORMANCE_AGGREGATION_STATUS_REASON,
                    {occupied, overflows, saturations,
                     FLIGHT_PERFORMANCE_AGGREGATE_CAPACITY});
}

bool IsRepeatedQualificationObservation(FlightRecorderProfile profile,
                                        FlightComponent component,
                                        FlightEvent event,
                                        uint16_t result,
                                        uint16_t reason,
                                        const std::array<uint64_t, 12>& facts) noexcept
{
  if (profile != FlightRecorderProfile::VIDEO_QUALIFICATION &&
      profile != FlightRecorderProfile::AV_STARTUP_QUALIFICATION)
    return false;

  std::size_t slot{};
  std::array<uint64_t, 16> key{};
  key[0] = static_cast<uint16_t>(component);
  key[1] = static_cast<uint16_t>(event);
  key[2] = reason;
  key[3] = result;
  std::size_t out = 4;
  const auto append = [&key, &out](uint64_t value) noexcept
  {
    if (out < key.size())
      key[out++] = value;
  };

  if (component == FlightComponent::WAYLAND_PRESENT &&
      (reason == 283 || reason == 271) &&
      (event == FlightEvent::STATE || event == FlightEvent::REJECT ||
       event == FlightEvent::ADMIT))
  {
    slot = reason == 283 ? 0 : 1;
    // facts[0] is a fresh diagnostic-opportunity ID; the remaining fields are the exact
    // predicate/output/runtime identities and result being observed.
    for (std::size_t i = 1; i < facts.size(); ++i)
      append(facts[i]);
  }
  else if (component == FlightComponent::WAYLAND_PRESENT &&
           (reason == 348 || reason == 349) &&
           (event == FlightEvent::STATE || event == FlightEvent::COMPLETE ||
            event == FlightEvent::DEFER))
  {
    slot = reason == 348 ? 2 : 3;
    // The per-opportunity and application-iteration IDs change on every poll. Callback
    // request/generation, surface generation and readiness are the state that matters.
    if (reason == 348)
    {
      append(facts[1]);
      append(facts[3]);
      append(facts[4]);
      for (std::size_t i = 5; i < facts.size(); ++i)
        append(facts[i]);
    }
    else
    {
      // Same callback state fields as reason 348; facts[2] is the application-loop iteration.
      append(facts[1]);
      append(facts[3]);
      append(facts[4]);
      for (std::size_t i = 5; i < facts.size(); ++i)
        append(facts[i]);
    }
  }
  else if (component == FlightComponent::RUNTIME && event == FlightEvent::STATE &&
           (reason == 252 || reason == 261))
  {
    slot = reason == 252 ? 4 : 5;
    for (const auto value : facts)
      append(value);
  }
  else if (component == FlightComponent::PQ_GUI_COORDINATOR &&
           event == FlightEvent::STATE && reason >= 1 && reason <= 14)
  {
    slot = 6 + reason - 1;
    // facts[0..1] are invocation/opportunity IDs. The remaining snapshot carries coordinator,
    // source, target, executor and completion identities and changes whenever the state does.
    for (std::size_t i = 2; i < facts.size(); ++i)
      append(facts[i]);
  }
  else if (component == FlightComponent::VIDEO_DIAGNOSTIC &&
           event == FlightEvent::STATE && reason >= 245 && reason <= 248)
  {
    // These four owner observations identify composition admission, exact-frame resolution,
    // frame transfer, and the paired resolution state. Their opportunity IDs are deliberately
    // excluded; all source, ticket, target, generation, and result fields remain in the key.
    // COMPOSITION_START_DECISION has both a transaction and opportunity prefix; the other
    // records have only the opportunity prefix. Transfer observations are keyed per runtime
    // owner so A/B/A interleaving cannot defeat unchanged-state suppression.
    slot = 14 + reason - 245;
    const std::size_t firstIdentityFact = (reason == 245 || reason == 247) ? 2 : 1;
    for (std::size_t i = firstIdentityFact; i < facts.size(); ++i)
      append(facts[i]);
    if (reason == 247)
      return !g_videoFrameInputTransferDeduplicator.ShouldRecord(facts[1], key);
  }
  else
    return false;

  return !g_qualificationObservationDeduplicator.ShouldRecord(slot, key);
}
void WriteAtExit() noexcept
{
  auto& state = State();
  if (!state.enabled || state.path.empty())
    return;
  // Summary rows are emitted after producer work has stopped, using the same bounded recorder
  // ring and fixed schema. Incomplete aggregation is reported by a final health row.
  FlushPerformanceAggregates();
  FILE* file = std::fopen(state.path.c_str(), "wb");
  if (!file)
    return;
  uint64_t recorded{};
  for (uint64_t i = 0; i < state.capacity; ++i)
  {
    const uint64_t stamp = state.records[i].stamp.load(std::memory_order_acquire);
    recorded += stamp != UINT64_MAX && (stamp & 1) == 0;
  }
  const uint64_t selected = state.durableHeader
                                 ? state.durableHeader->selected.load(std::memory_order_acquire)
                                 : state.fallbackSelected.load(std::memory_order_acquire);
  const uint64_t totalAttempts = state.durableHeader
                                     ? state.durableHeader->selected.load(std::memory_order_acquire) +
                                           state.durableHeader->filtered.load(std::memory_order_acquire)
                                     : state.fallbackSelected.load(std::memory_order_acquire) +
                                           state.filtered.load(std::memory_order_acquire);
  const uint64_t highestOccupancy =
      state.durableHeader
          ? state.durableHeader->highestOccupancy.load(std::memory_order_acquire)
          : state.highestOccupancy.load(std::memory_order_acquire);
  uint64_t firstSequence = UINT64_MAX;
  uint64_t lastSequence{};
  for (uint64_t i = 0; i < state.capacity; ++i)
  {
    const auto& e = state.records[i];
    const uint64_t stamp = e.stamp.load(std::memory_order_acquire);
    if (stamp == UINT64_MAX || (stamp & 1) != 0)
      continue;
    firstSequence = std::min(firstSequence, e.sequence);
    lastSequence = std::max(lastSequence, e.sequence);
  }
  const uint64_t overwritten =
      state.durableHeader ? state.durableHeader->overwritten.load(std::memory_order_acquire)
                          : state.overwritten.load(std::memory_order_acquire);
  const uint64_t writeFailures =
      state.durableHeader ? state.durableHeader->writeFailures.load(std::memory_order_acquire)
                          : state.writeFailures.load(std::memory_order_acquire);
  const uint64_t filtered =
      state.durableHeader ? state.durableHeader->filtered.load(std::memory_order_acquire)
                          : state.filtered.load(std::memory_order_acquire);
  // A bounded prefix/tail recorder intentionally replaces older tail records. Report that
  // separately from records which could not be committed; otherwise a rolling trace looks
  // like writer loss even when every selected event was successfully written.
  const uint64_t uncommitted =
      selected > recorded + overwritten ? selected - recorded - overwritten : 0;
  std::fprintf(
      file,
      "{\"schema\":4,\"session\":%llu,\"capacity\":%llu,\"profile\":\"%s\","
      "\"recorded\":%llu,\"attempted\":%llu,\"selected\":%llu,\"overwritten\":%llu,"
      "\"write_failures\":%llu,\"filtered\":%llu,\"highest_occupancy\":%llu,"
      "\"profile_valid\":%s,\"dropped\":%llu,"
      "\"first_sequence\":%llu,"
      "\"last_sequence\":%llu}\n",
      static_cast<unsigned long long>(state.session),
      static_cast<unsigned long long>(state.capacity), FlightRecorderProfileName(state.profile),
      static_cast<unsigned long long>(recorded), static_cast<unsigned long long>(totalAttempts),
      static_cast<unsigned long long>(selected),
      static_cast<unsigned long long>(overwritten), static_cast<unsigned long long>(writeFailures),
      static_cast<unsigned long long>(filtered),
      static_cast<unsigned long long>(highestOccupancy),
      state.profileValid ? "true" : "false", static_cast<unsigned long long>(uncommitted),
      static_cast<unsigned long long>(firstSequence),
      static_cast<unsigned long long>(lastSequence));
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
  const char* requireSidecar = std::getenv("KODI_VULKAN_FLIGHT_RECORDER_REQUIRE_SIDECAR");
  state.sidecarRequired = requireSidecar && std::strcmp(requireSidecar, "1") == 0;
  const char* profile = std::getenv("KODI_VULKAN_FLIGHT_PROFILE");
  state.profile = ParseFlightRecorderProfile(
      profile ? std::string_view{profile} : "FULL", state.profileValid);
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
  state.sidecarPath = state.path + ".flightbin";
  if (const char* sidecarPath = std::getenv("KODI_VULKAN_FLIGHT_RECORDER_SIDECAR");
      sidecarPath && *sidecarPath)
    state.sidecarPath = sidecarPath;
  const std::string& durablePath = state.sidecarPath;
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
      state.durableHeader->version = 4;
      state.durableHeader->recordBytes = sizeof(EventRecord);
      state.durableHeader->capacity = capacity;
      state.durableHeader->session = state.session;
      state.durableHeader->profile = static_cast<uint32_t>(state.profile);
      state.durableHeader->reserved = state.profileValid ? 1U : 0U;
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
  if (state.sidecarRequired && !state.durableHeader)
  {
    std::fprintf(stderr, "FlightRecorder disabled: required shared sidecar unavailable (%s)\n",
                 state.sidecarPath.c_str());
    state.path.clear();
    return;
  }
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

FlightRecorderProfile ParseFlightRecorderProfile(std::string_view value, bool& valid) noexcept
{
  auto equals = [value](std::string_view expected)
  {
    if (value.size() != expected.size())
      return false;
    for (size_t i = 0; i < value.size(); ++i)
    {
      char actual = value[i];
      char wanted = expected[i];
      if (actual >= 'a' && actual <= 'z')
        actual = static_cast<char>(actual - 'a' + 'A');
      if (wanted >= 'a' && wanted <= 'z')
        wanted = static_cast<char>(wanted - 'a' + 'A');
      if (actual != wanted)
        return false;
    }
    return true;
  };
  valid = true;
  if (equals("FULL"))
    return FlightRecorderProfile::FULL;
  if (equals("CLOCK_CADENCE"))
    return FlightRecorderProfile::CLOCK_CADENCE;
  if (equals("VULKAN_PRESENTATION"))
    return FlightRecorderProfile::VULKAN_PRESENTATION;
  if (equals("SHUTDOWN_OWNERSHIP"))
    return FlightRecorderProfile::SHUTDOWN_OWNERSHIP;
  if (equals("SLOT_ADMISSION"))
    return FlightRecorderProfile::SLOT_ADMISSION;
  if (equals("OWNER_PROGRESS"))
    return FlightRecorderProfile::OWNER_PROGRESS;
  if (equals("RENDERER_COMPARISON"))
    return FlightRecorderProfile::RENDERER_COMPARISON;
  if (equals("GUI_NAVIGATION"))
    return FlightRecorderProfile::GUI_NAVIGATION;
  if (equals("VIDEO_QUALIFICATION"))
    return FlightRecorderProfile::VIDEO_QUALIFICATION;
  if (equals("AV_STARTUP_QUALIFICATION"))
    return FlightRecorderProfile::AV_STARTUP_QUALIFICATION;
  if (equals("GUI_CAUSALITY"))
    return FlightRecorderProfile::GUI_CAUSALITY;
  if (equals("APPLICATION_LATENCY"))
    return FlightRecorderProfile::APPLICATION_LATENCY;
  if (equals("DATABASE_PERFORMANCE"))
    return FlightRecorderProfile::DATABASE_PERFORMANCE;
  if (equals("MEMORY_PERFORMANCE"))
    return FlightRecorderProfile::MEMORY_PERFORMANCE;
  valid = false;
  return FlightRecorderProfile::FULL;
}

const char* FlightRecorderProfileName(FlightRecorderProfile profile) noexcept
{
  switch (profile)
  {
    case FlightRecorderProfile::FULL:
      return "FULL";
    case FlightRecorderProfile::CLOCK_CADENCE:
      return "CLOCK_CADENCE";
    case FlightRecorderProfile::VULKAN_PRESENTATION:
      return "VULKAN_PRESENTATION";
    case FlightRecorderProfile::SHUTDOWN_OWNERSHIP:
      return "SHUTDOWN_OWNERSHIP";
    case FlightRecorderProfile::SLOT_ADMISSION:
      return "SLOT_ADMISSION";
    case FlightRecorderProfile::OWNER_PROGRESS:
      return "OWNER_PROGRESS";
    case FlightRecorderProfile::RENDERER_COMPARISON:
      return "RENDERER_COMPARISON";
    case FlightRecorderProfile::GUI_NAVIGATION:
      return "GUI_NAVIGATION";
    case FlightRecorderProfile::VIDEO_QUALIFICATION:
      return "VIDEO_QUALIFICATION";
    case FlightRecorderProfile::AV_STARTUP_QUALIFICATION:
      return "AV_STARTUP_QUALIFICATION";
    case FlightRecorderProfile::GUI_CAUSALITY:
      return "GUI_CAUSALITY";
    case FlightRecorderProfile::APPLICATION_LATENCY:
      return "APPLICATION_LATENCY";
    case FlightRecorderProfile::DATABASE_PERFORMANCE:
      return "DATABASE_PERFORMANCE";
    case FlightRecorderProfile::MEMORY_PERFORMANCE:
      return "MEMORY_PERFORMANCE";
  }
  return "FULL";
}

bool FlightRecorderProfileAllows(FlightRecorderProfile profile,
                                 FlightComponent component,
                                 FlightEvent event,
                                 uint16_t reason) noexcept
{
  if (profile == FlightRecorderProfile::FULL ||
      (profile == FlightRecorderProfile::SHUTDOWN_OWNERSHIP &&
       component == FlightComponent::PYTHON_LIFECYCLE))
    return true;

  if (component == FlightComponent::WAYLAND_PRESENT &&
      reason == static_cast<uint16_t>(FlightGenericSdrPresentReason::OWNER_PRESENTATION_RELEASE))
    return (event == FlightEvent::ADMIT || event == FlightEvent::COMPLETE) &&
           (profile == FlightRecorderProfile::OWNER_PROGRESS ||
            profile == FlightRecorderProfile::VULKAN_PRESENTATION ||
            profile == FlightRecorderProfile::SLOT_ADMISSION ||
            profile == FlightRecorderProfile::VIDEO_QUALIFICATION);

  if (profile == FlightRecorderProfile::GUI_CAUSALITY)
  {
    if (component == FlightComponent::COMPOSITION)
      return ((reason == 1 || reason == 2) &&
              (event == FlightEvent::ADMIT || event == FlightEvent::REJECT)) ||
             (reason == 310 &&
              (event == FlightEvent::ADMIT || event == FlightEvent::REJECT));
    if (component == FlightComponent::WAYLAND_PRESENT)
      return reason == 0 &&
             (event == FlightEvent::COMPLETE || event == FlightEvent::REJECT);
    if (component == FlightComponent::GUI_APPLICATION)
      return reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_CONTROL_DIRTY_TRANSITION) ||
             reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_CONTROL_PROCESS_CAUSE) ||
             reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_WINDOW_DIRTY_CONTRIBUTION) ||
             reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_INVALIDATION_LATCH) ||
             reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_WINDOW_LIFECYCLE) ||
             reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_RECONSTRUCTION_DISPOSITION) ||
             reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_RETENTION_ELIGIBILITY) ||
             reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_DIRTY_INVALIDATION) ||
             reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_CONTENT_GENERATION_COMPLETED) ||
             reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_TARGET_WORK_COMPLETED) ||
             reason == static_cast<uint16_t>(FlightGuiPathReason::APPLICATION_SCHEDULER_ELIGIBILITY) ||
             reason == static_cast<uint16_t>(FlightGuiPathReason::APPLICATION_WAKE_ATTRIBUTION) ||
             reason == static_cast<uint16_t>(FlightGuiPathReason::APPLICATION_OUTPUT_WAIT) ||
             reason == static_cast<uint16_t>(FlightGuiPathReason::APPLICATION_VIDEO_SELECTION_WAIT) ||
             reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_DIALOG_AFTER_RENDER_PROPAGATION) ||
             reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_UNRENDERED_CHECK) ||
             reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_INACTIVE_DIALOG_PROCESS_SUMMARY) ||
             reason == static_cast<uint16_t>(FlightGuiPathReason::OWNER_WAKE_NOTIFICATION) ||
             reason == static_cast<uint16_t>(FlightGuiPathReason::OWNER_WAIT_BOUNDARY);
    return false;
  }

  // Selective application latency keeps only bounded application operations and Python API
  // summaries. Producer-side callers use ApplicationLatencyEnabled/FlightDiagnosticSpan's
  // matching admission; this allowlist is the independent storage boundary.
  if (profile == FlightRecorderProfile::APPLICATION_LATENCY)
  {
    if (component == FlightComponent::GUI_APPLICATION)
    {
      const auto guiReason = static_cast<uint16_t>(FlightGuiPathReason::APPLICATION_LOOP);
      const auto frameReason = static_cast<uint16_t>(FlightGuiPathReason::APPLICATION_FRAME_MOVE);
      const auto processOperation =
          static_cast<uint16_t>(FlightGuiPathReason::APPLICATION_PROCESS_OPERATION);
      if ((reason == guiReason || reason == frameReason || reason == processOperation) &&
          (event == FlightEvent::SPAN_BEGIN || event == FlightEvent::SPAN_END))
        return true;
      if (reason == 82) // CAUSAL::ITERATION
        return event == FlightEvent::SPAN_BEGIN || event == FlightEvent::SPAN_END;
      if (reason == 83) // CAUSAL::DISPATCH
        return event == FlightEvent::ADMIT || event == FlightEvent::COMPLETE;
      if (reason == 97) // CAUSAL::WAIT_DEADLINE
        return event == FlightEvent::ADMIT || event == FlightEvent::COMPLETE;
      if (reason == 106 || (reason >= 107 && reason <= 112))
        return event == FlightEvent::STATE;
      if (reason == 114) // CAUSAL::DATABASE_OPERATION
        return event == FlightEvent::STATE;
      if (reason == 113)
        return event == FlightEvent::ADMIT || event == FlightEvent::SPAN_BEGIN ||
               event == FlightEvent::SPAN_END || event == FlightEvent::COMPLETE;
      return false;
    }
    if (component == FlightComponent::PYTHON_LIFECYCLE)
      return event == FlightEvent::STATE &&
             (reason == static_cast<uint16_t>(KODI::PYTHON::FLIGHT::Event::GilSlow) ||
              reason == static_cast<uint16_t>(KODI::PYTHON::FLIGHT::Event::ApiBatch) ||
              reason == static_cast<uint16_t>(KODI::PYTHON::FLIGHT::Event::ApiGilBatch));
    return false;
  }

  // A dedicated, sparse input-to-WSI causal chain. Do not inherit either broad GUI or
  // ownership families: GUI navigation samples are already bounded per exact watermark.
  if (profile == FlightRecorderProfile::GUI_NAVIGATION)
  {
    if (component == FlightComponent::VULKAN_SUBMISSION)
      return (event == FlightEvent::SUBMIT || event == FlightEvent::REJECT) &&
             reason == static_cast<uint16_t>(FlightVulkanSubmitReason::COMMAND_STAGE_ASSOCIATION);
    if (component == FlightComponent::GUI_APPLICATION)
      return ((event == FlightEvent::SELECT || event == FlightEvent::REJECT) &&
              reason == static_cast<uint16_t>(FlightGuiPathReason::
                                                  GUI_NAVIGATION_SNAPSHOT_SELECTED)) ||
             (event == FlightEvent::STATE &&
              reason == static_cast<uint16_t>(FlightGuiPathReason::
                                                  GUI_NAVIGATION_SNAPSHOT_ADVANCED)) ||
             (event == FlightEvent::STATE &&
              (reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_ACTION_DISPATCH) ||
               reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_KEY_ACTION) ||
               reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_MUTATION) ||
               reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_FOCUS_MUTATION) ||
               reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_CONTENT))) ||
             (event == FlightEvent::RETIRE &&
              reason == static_cast<uint16_t>(FlightGuiPathReason::
                                                  GUI_NAVIGATION_SNAPSHOT_RETIRED));
    if (component == FlightComponent::COMPOSITION)
      return (event == FlightEvent::STATE && reason ==
                  static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_COMPOSITION)) ||
             ((event == FlightEvent::SUBMIT || event == FlightEvent::STATE) && reason ==
                  static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_GPU_SUBMIT)) ||
             ((event == FlightEvent::COMPLETE || event == FlightEvent::STATE) && reason ==
                  static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_GPU_COMPLETE)) ||
             (event == FlightEvent::STATE &&
              (reason == static_cast<uint16_t>(FlightGuiPathReason::
                                                   GUI_NAVIGATION_COMPOSITION_TARGET) ||
               reason == static_cast<uint16_t>(FlightGuiPathReason::
                                                   GUI_NAVIGATION_COMPOSITION_SNAPSHOT) ||
               reason == static_cast<uint16_t>(FlightGuiPathReason::
                                                   GUI_NAVIGATION_COMPOSITION_TARGET_COMPLETE) ||
               reason == static_cast<uint16_t>(FlightGuiPathReason::
                                                   GUI_NAVIGATION_COMPOSITION_SNAPSHOT_COMPLETE)));
    if (component == FlightComponent::VULKAN_OUTPUT)
      return ((event == FlightEvent::SUBMIT || event == FlightEvent::STATE ||
               event == FlightEvent::REJECT) && reason ==
                  static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_OUTPUT_SUBMIT)) ||
             ((event == FlightEvent::COMPLETE || event == FlightEvent::STATE) && reason ==
                  static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_OUTPUT_COMPLETE)) ||
             (event == FlightEvent::STATE &&
              (reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_OUTPUT_SOURCE) ||
               reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_OUTPUT_SNAPSHOT) ||
               reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_OUTPUT_TARGET) ||
               reason == static_cast<uint16_t>(FlightGuiPathReason::
                                                   GUI_NAVIGATION_OUTPUT_TARGET_COMPLETE) ||
               reason == static_cast<uint16_t>(FlightGuiPathReason::
                                                   GUI_NAVIGATION_OUTPUT_SNAPSHOT_COMPLETE)));
    if (component == FlightComponent::WAYLAND_PRESENT)
      return ((event == FlightEvent::SUBMIT || event == FlightEvent::REJECT ||
               event == FlightEvent::DEFER || event == FlightEvent::STATE) &&
              reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_WSI_PRESENT)) ||
             (event == FlightEvent::STATE &&
              (reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_WSI_SNAPSHOT) ||
               reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_WSI_OUTPUT))) ||
             (event == FlightEvent::COMPLETE &&
              reason == static_cast<uint16_t>(
                            FlightRendererComparisonReason::WAYLAND_FEEDBACK_PRESENTED)) ||
             (event == FlightEvent::REJECT &&
              reason == static_cast<uint16_t>(
                            FlightRendererComparisonReason::WAYLAND_FEEDBACK_DISCARDED)) ||
             (reason == 0 && (event == FlightEvent::COMPLETE || event == FlightEvent::REJECT));
    return false;
  }

  if (profile == FlightRecorderProfile::VIDEO_QUALIFICATION)
  {
    // Start from the exact source/slot/output/presentation allowlist. Repeated gate observations
    // are retained once per unchanged identity by IsRepeatedQualificationObservation(), rather
    // than dropping a whole event kind and losing the first refusal or a later recovery.
    if (component == FlightComponent::RUNTIME && event == FlightEvent::STATE && reason == 260)
      return false; // Per-operation GUI target-pool inventory; lifecycle transitions remain.
    if (component == FlightComponent::VIDEO_PRODUCER && event == FlightEvent::STATE &&
        (reason == 40 || reason == 41 || reason == 42 || reason == 93 || reason == 94))
      return false; // Pool/reader census and queue-lock observations, not source work transitions.
    if (component == FlightComponent::VIDEO_DIAGNOSTIC && event == FlightEvent::STATE &&
        reason >= 240 && reason <= 249)
    {
      if (reason >= 245 && reason <= 248)
        return true; // Sparse source-aware handoff observations; unchanged opportunities dedup.
      return false; // Per-refresh polling snapshots remain excluded.
    }
    if (component == FlightComponent::WAYLAND_PRESENT && event == FlightEvent::STATE &&
        (reason == static_cast<uint16_t>(FlightWaylandOutputDiagnosticReason::OUTPUT_SELECTION) ||
         reason == static_cast<uint16_t>(FlightWaylandOutputDiagnosticReason::REALIZED_CONTRACT) ||
         (reason >= static_cast<uint16_t>(
                        FlightWaylandOutputDiagnosticReason::IMAGE_DESCRIPTION_MARSHALLED) &&
          reason <= static_cast<uint16_t>(
                        FlightWaylandOutputDiagnosticReason::IMAGE_DESCRIPTION_PRESENT_BINDING_DETAILS))))
      return true; // Activation routing, realized output and one-shot description-to-WSI join.
    if (component == FlightComponent::WAYLAND_PRESENT &&
        reason >= static_cast<uint16_t>(FlightWaylandPresentationProgressReason::CANDIDATE_ARMED_WAKE) &&
        reason <= static_cast<uint16_t>(
                      FlightWaylandPresentationProgressReason::CANDIDATE_ATTACHMENT_OWNER_COMPLETION))
      return event == FlightEvent::STATE || event == FlightEvent::ADMIT ||
             event == FlightEvent::DEFER ||
             (reason == static_cast<uint16_t>(
                            FlightWaylandPresentationProgressReason::
                                CANDIDATE_ATTACHMENT_OWNER_COMPLETION) &&
              event == FlightEvent::REJECT);
    // Keep only the bounded per-source operation/contributor/envelope/policy witnesses;
    // do not inherit VULKAN_PRESENTATION's blanket VIDEO_RENDERER state admission here.
    if (component == FlightComponent::VIDEO_RENDERER && event == FlightEvent::STATE)
      return reason >=
                 static_cast<uint16_t>(FlightVideoQualificationReason::AUTHORIZED_OPERATION) &&
             reason <= static_cast<uint16_t>(FlightVideoQualificationReason::POLICY_DECISION);
    return FlightRecorderProfileAllows(FlightRecorderProfile::SLOT_ADMISSION, component, event,
                                       reason);
  }

  if (profile == FlightRecorderProfile::AV_STARTUP_QUALIFICATION)
  {
    // AV startup keeps the VIDEO_QUALIFICATION causal chain but drops its repeated
    // per-RenderEx inventories and readiness snapshots. Exact WSI submission (reason 118),
    // feedback, failed final admission (reason 271), and lifecycle transitions remain.
    if (component == FlightComponent::RENDER_MANAGER && event == FlightEvent::SPAN_END &&
        reason == 11)
      return false;
    if (component == FlightComponent::OUTPUT_SLOT && event == FlightEvent::SELECT &&
        reason == 208)
      return false; // Repeated per-opportunity snapshot; exact slot transitions remain.
    if (component == FlightComponent::WAYLAND_PRESENT)
    {
      if ((event == FlightEvent::STATE &&
           (reason == 297 || reason == 320 || reason == 332 || reason == 325 ||
            reason == 326 || reason == 335 || reason == 122)) ||
          (event == FlightEvent::ADMIT && reason == 261))
        return false; // Unrelated per-render inventories; causal readiness gates are deduplicated.
    }
    if (component == FlightComponent::AUDIO_CLOCK)
    {
      const auto av = static_cast<uint16_t>(FlightAvStartupReason::TIMELINE_BOUNDARY);
      return reason == 0 || (reason >= 10 && reason <= 27) ||
             (reason >= av && reason <=
                                  static_cast<uint16_t>(FlightAvStartupReason::AUDIO_SYNC_CORRECTION));
    }
    if (component == FlightComponent::PLAYBACK_CONTROL)
      return reason >= static_cast<uint16_t>(FlightAvStartupReason::TIMELINE_BOUNDARY) &&
             reason <= static_cast<uint16_t>(FlightAvStartupReason::CLOCK_RESYNC_SENT);

    return FlightRecorderProfileAllows(FlightRecorderProfile::VIDEO_QUALIFICATION, component,
                                       event, reason);
  }

  // Explicit allowlist: filter before reserving a recorder slot. Do not inherit
  // cross-profile rejection or repeated per-predicate/owner polling events.
  if (profile == FlightRecorderProfile::OWNER_PROGRESS)
  {
    if (component == FlightComponent::DECODER)
      return event == FlightEvent::ADMIT || event == FlightEvent::REJECT;
    if (component == FlightComponent::GUI_APPLICATION)
      // Keep the existing owner/render/presentation call boundaries in addition to the
      // application loop and wait spans. They let OWNER_PROGRESS distinguish time spent in
      // Process(), RenderFrame(), PresentRender(), or native progression without retaining the
      // much noisier per-predicate polling snapshots.
      return reason == 1 || reason == 2 || reason == 3 || reason == 18 || reason == 19 ||
             reason == 20 || reason == 39 || reason == 40 || reason == 41;
    if (component == FlightComponent::RENDER_MANAGER)
      // reason 11 is a per-RenderManager::FrameMove inventory. The actual application owner
      // FrameMove span is GUI_APPLICATION reason 2, scheduler decisions/resource context are
      // reasons 300/302, and slot lifecycle is retained as transitions.
      return reason == 10 || reason == 269 || reason == 300 || reason == 301 || reason == 302 ||
             (reason == 0 && (event == FlightEvent::ADMIT || event == FlightEvent::SELECT ||
                              event == FlightEvent::RETIRE || event == FlightEvent::FREE));
    if (component == FlightComponent::WAYLAND_PRESENT)
    {
      if (reason >= static_cast<uint16_t>(FlightWaylandPresentationProgressReason::CANDIDATE_ARMED_WAKE) &&
          reason <= static_cast<uint16_t>(
                        FlightWaylandPresentationProgressReason::CANDIDATE_ATTACHMENT_OWNER_COMPLETION))
        return event == FlightEvent::STATE || event == FlightEvent::ADMIT ||
               event == FlightEvent::DEFER ||
               (reason == static_cast<uint16_t>(
                              FlightWaylandPresentationProgressReason::
                                  CANDIDATE_ATTACHMENT_OWNER_COMPLETION) &&
                event == FlightEvent::REJECT);
      // Reason 0 SELECT is the repeated per-PresentRender PQ-readiness snapshot. It is not a
      // transition and its source/output readiness is covered by the exact scheduler, PQ
      // admission, publication, and presenter lifecycle records retained by this profile. Keep
      // reason-0 feedback COMPLETE/REJECT and all exact callback request/done/cancel events.
      // reason 116 ADMIT repeats the wait-entry snapshot; reason 113 carries that exact wait's
      // callback generation, result, and duration. Keep callback request, done/reject, and
      // retirement/cancellation transitions.
      if (reason == 116)
        return event == FlightEvent::RETIRE;
      // Retain the exact WSI acquire result and the already-paired vkQueuePresentKHR call
      // boundaries. These are sparse call-boundary evidence, not per-frame readiness polls.
      return (reason == 0 && event != FlightEvent::SELECT) || reason == 100 || reason == 101 ||
             reason == 114 || reason == 113 || reason == 115 || reason == 209 || reason == 274 ||
             reason == 275 || reason == 308 || reason == 309;
    }
    if (component == FlightComponent::VIDEO_PRODUCER)
      // QueueAuthority already brackets the potentially blocking graphics-queue mutex acquire.
      return reason == 93 || reason == 94;
    if (component == FlightComponent::PQ_GUI_COORDINATOR)
      return reason == 7 || reason == 8 || reason == 9;
    return component == FlightComponent::VIDEO_RENDERER ||
           component == FlightComponent::OUTPUT_SLOT || component == FlightComponent::COMPOSITION ||
           component == FlightComponent::RESOURCE_ADMISSION ||
           (component == FlightComponent::VULKAN_COMMAND &&
            (event == FlightEvent::SUBMIT || event == FlightEvent::COMPLETE ||
             event == FlightEvent::RETIRE || event == FlightEvent::FREE)) ||
           component == FlightComponent::PLAYBACK_CONTROL;
  }

  if (profile == FlightRecorderProfile::RENDERER_COMPARISON)
  {
    if (event == FlightEvent::REJECT || event == FlightEvent::REVOKE)
      return true;
    // Ownership snapshots are emitted by runtime quiescence only when its state changes.
    // Preserve them without enabling high-volume per-attempt GUI lifecycle records.
    if (component == FlightComponent::RUNTIME && event == FlightEvent::STATE)
      return reason >= 250 && reason <= 256;
    // Keep only the bounded query capability and exact GPU timestamp result here.
    // Full queue/source submission correlation is a separate recorder qualification.
    if (component == FlightComponent::VULKAN_SUBMISSION)
      return (reason == static_cast<uint16_t>(FlightVulkanSubmitReason::GPU_TIMESTAMPS) &&
              event == FlightEvent::COMPLETE) ||
             (reason == static_cast<uint16_t>(FlightVulkanSubmitReason::GPU_TIMESTAMP_CAPABILITY) &&
              event == FlightEvent::STATE);
    if (component == FlightComponent::LIBPLACEBO_SUBMISSION)
      return false; // Source-to-GPU correlation remains outside this bounded timestamp profile.
    if (component == FlightComponent::COMPOSITION && event == FlightEvent::STATE && reason == 3)
      return true; // exact source/ticket -> command instance and target binding
    if (component == FlightComponent::COMPOSITION && event == FlightEvent::STATE &&
        reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_COMPOSITION))
      return true;
    if (component == FlightComponent::GUI_APPLICATION)
      return reason == 1 || reason == 2 || reason == 3 || reason == 18 || reason == 19 ||
             reason == 20 || reason == 39 || reason == 40 || reason == 41 ||
             reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_KEY_ACTION) ||
             reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_CONTENT);
    if (component == FlightComponent::RENDER_MANAGER)
      return reason == 10 || (reason == 31 && event == FlightEvent::STATE) || reason == 269 ||
             reason == 300 || reason == 301 || reason == 302 ||
             reason == static_cast<uint16_t>(
                           FlightRendererComparisonReason::RENDER_MANAGER_BACKEND_BEGIN) ||
             reason == static_cast<uint16_t>(
                           FlightRendererComparisonReason::RENDER_MANAGER_BACKEND_END) ||
             (reason == 0 && (event == FlightEvent::ADMIT || event == FlightEvent::SELECT ||
                              event == FlightEvent::RETIRE || event == FlightEvent::FREE));
    if (component == FlightComponent::WAYLAND_PRESENT)
      return (reason == 0 && (event == FlightEvent::COMPLETE || event == FlightEvent::REJECT)) ||
             (reason >= 112 && reason <= 122) || reason == 333 ||
             (reason >= static_cast<uint16_t>(FlightWaylandPresentationProgressReason::CANDIDATE_ARMED_WAKE) &&
              reason <= static_cast<uint16_t>(
                            FlightWaylandPresentationProgressReason::CANDIDATE_ATTACHMENT_OWNER_COMPLETION)) ||
             (reason >=
                  static_cast<uint16_t>(FlightRendererComparisonReason::EGL_PRESENT_DECISION) &&
              reason <= static_cast<uint16_t>(
                            FlightRendererComparisonReason::WAYLAND_FEEDBACK_DISCARDED)) ||
             reason == 100 || reason == 101 || reason == 274 || reason == 275 || reason == 308 ||
             reason == 309 ||
             reason == static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_WSI_PRESENT);
    if (component == FlightComponent::DECODER)
      return event == FlightEvent::ADMIT || event == FlightEvent::REJECT;
    if (component == FlightComponent::RESOURCE_ADMISSION)
      return (event == FlightEvent::DEFER &&
              (reason ==
                   static_cast<uint16_t>(FlightResourceAdmissionReason::COMPOSITION_ATTEMPT) ||
               reason == static_cast<uint16_t>(FlightResourceAdmissionReason::PQ_ATTEMPT))) ||
             (event == FlightEvent::STATE &&
              reason >= static_cast<uint16_t>(FlightResourceAdmissionReason::COMPOSITION_TARGET) &&
              reason <= static_cast<uint16_t>(FlightResourceAdmissionReason::PQ_EXECUTOR));
    if (component == FlightComponent::VIDEO_PRODUCER && event == FlightEvent::STATE &&
        reason >= static_cast<uint16_t>(FlightProducerTargetReason::CAPACITY_SNAPSHOT) &&
        reason <= static_cast<uint16_t>(FlightProducerTargetReason::PRESENTATION_USE))
      return true;
    if (component == FlightComponent::SDR_OUTPUT_LIFECYCLE ||
        component == FlightComponent::PQ_GUI_COORDINATOR ||
        component == FlightComponent::OUTPUT_SLOT || component == FlightComponent::COMPOSITION ||
        component == FlightComponent::VULKAN_OUTPUT)
      return event != FlightEvent::STATE || reason == 207;
    if (component == FlightComponent::VIDEO_RENDERER ||
        component == FlightComponent::VIDEO_PRODUCER ||
        component == FlightComponent::PLAYBACK_CONTROL)
      return event != FlightEvent::STATE;
    if (component == FlightComponent::VULKAN_COMMAND)
      return (event == FlightEvent::STATE && reason <= 1) || event == FlightEvent::SUBMIT ||
             event == FlightEvent::COMPLETE || event == FlightEvent::RETIRE ||
             event == FlightEvent::FREE;
    return false;
  }

  // SLOT_ADMISSION keeps the exact source/slot/execution/presentation lineage from the
  // Vulkan-presentation profile while excluding recurring diagnostic polls which dominated
  // the incomplete Track-B capture. These are profile-local exclusions; existing profiles keep
  // their historical behavior, including their cross-profile REJECT/REVOKE retention.
  if (profile == FlightRecorderProfile::SLOT_ADMISSION)
  {
    if (component == FlightComponent::GUI_OUTPUT_LIFECYCLE && reason >= 343 && reason <= 347 &&
        event == FlightEvent::STATE)
      return false; // Repeated SDR/VIDEO_GUI owner snapshots; lifecycle transitions remain.
    if (component == FlightComponent::WAYLAND_PRESENT && reason >= 343 && reason <= 347 &&
        event == FlightEvent::STATE)
      return false; // Same numeric range, separate PresentRender owner snapshots.
    if (component == FlightComponent::WAYLAND_PRESENT && reason == 270 &&
        event == FlightEvent::STATE)
      return false; // Uncorrelated predicate inventory; qualified callback gates are deduplicated.
    if (component == FlightComponent::VIDEO_DIAGNOSTIC && reason >= 240 && reason <= 249 &&
        event != FlightEvent::REJECT && event != FlightEvent::REVOKE)
      return false; // Detailed per-frame video diagnostics; source/readiness owners remain.
    if (component == FlightComponent::VIDEO_PRODUCER && (reason == 93 || reason == 94) &&
        event == FlightEvent::STATE)
      return false; // Queue-mutex timing is not slot ownership evidence.
    if (component == FlightComponent::WAYLAND_PRESENT && event == FlightEvent::STATE &&
        (reason == 322 || reason == 323 || reason == 324 || reason == 327 || reason == 330 ||
         reason == 334))
      return false; // Repeated owner-entry/environment/poll snapshots.
  }

  // Containment and explicit revocation are cross-profile safety evidence.
  if (event == FlightEvent::REJECT || event == FlightEvent::REVOKE)
    return true;

  const auto is = [component, event, reason](FlightComponent c, FlightEvent e, uint16_t r = 0)
  { return component == c && event == e && (r == 0 || reason == r); };
  switch (profile)
  {
    case FlightRecorderProfile::FULL:
      return true;
    case FlightRecorderProfile::CLOCK_CADENCE:
      return is(FlightComponent::RENDER_MANAGER, FlightEvent::SELECT, 10) ||
             is(FlightComponent::RENDER_MANAGER, FlightEvent::SPAN_END, 11) ||
             component == FlightComponent::VIDEO_RENDERER ||
             component == FlightComponent::DECODER || component == FlightComponent::AUDIO_CLOCK ||
             component == FlightComponent::VIDEO_OUTPUT_AUTHORITY ||
             component == FlightComponent::OUTPUT_SLOT ||
             component == FlightComponent::PQ_GUI_COORDINATOR ||
             component == FlightComponent::SDR_OUTPUT_LIFECYCLE ||
             component == FlightComponent::COMPOSITION ||
             component == FlightComponent::RESOURCE_ADMISSION ||
             component == FlightComponent::PLAYBACK_CONTROL ||
             component == FlightComponent::VIDEO_PRODUCER ||
             (component == FlightComponent::VIDEO_DIAGNOSTIC && reason >= 240 && reason <= 249) ||
             (component == FlightComponent::VULKAN_COMMAND &&
              (event == FlightEvent::SUBMIT || event == FlightEvent::COMPLETE)) ||
             (component == FlightComponent::VULKAN_OUTPUT && event != FlightEvent::STATE) ||
             (component == FlightComponent::WAYLAND_PRESENT &&
              (reason == 0 || reason == 112 || (reason >= 113 && reason <= 122) ||
               (reason >= 270 && reason <= 275))) ||
             (component == FlightComponent::GUI_APPLICATION &&
              (reason == 8 || reason == 9 || reason == 10 || reason == 11 || reason == 12 ||
               reason == 23 || reason == 26 || reason == 35 || reason == 36 || reason == 37 ||
               reason == 38)) ||
             (component == FlightComponent::GUI_OUTPUT_LIFECYCLE && reason >= 101 &&
              reason <= 104) ||
             component == FlightComponent::VULKAN_SUBMISSION ||
             component == FlightComponent::LIBPLACEBO_SUBMISSION;
    case FlightRecorderProfile::VULKAN_PRESENTATION:
      return is(FlightComponent::RENDER_MANAGER, FlightEvent::SELECT, 10) ||
             component == FlightComponent::VIDEO_RENDERER ||
             component == FlightComponent::VULKAN_COMMAND ||
             component == FlightComponent::VULKAN_OUTPUT ||
             component == FlightComponent::OUTPUT_SLOT ||
             component == FlightComponent::COMPOSITION ||
             component == FlightComponent::VIDEO_PRODUCER ||
             (component == FlightComponent::VIDEO_DIAGNOSTIC && reason >= 240 && reason <= 249) ||
             component == FlightComponent::VULKAN_SUBMISSION ||
             component == FlightComponent::LIBPLACEBO_SUBMISSION ||
             component == FlightComponent::PRESENTATION_OWNERSHIP ||
             component == FlightComponent::GUI_OUTPUT_LIFECYCLE ||
             component == FlightComponent::PQ_GUI_COORDINATOR ||
             component == FlightComponent::SDR_OUTPUT_LIFECYCLE ||
             component == FlightComponent::RESOURCE_ADMISSION ||
             (component == FlightComponent::WAYLAND_PRESENT &&
              (reason == 0 || reason == 100 || reason == 101 || reason == 102 || reason == 103 ||
               reason == 104 || reason == 105 || reason == 106 || reason == 110 || reason == 111 ||
               reason == 112 || (reason >= 113 && reason <= 122) ||
               (reason >= 270 && reason <= 282) || (reason >= 284 && reason <= 349) ||
               (reason >= static_cast<uint16_t>(FlightWaylandPresentationProgressReason::CANDIDATE_ARMED_WAKE) &&
                reason <= static_cast<uint16_t>(
                              FlightWaylandPresentationProgressReason::CANDIDATE_ATTACHMENT_OWNER_COMPLETION))));
    case FlightRecorderProfile::SHUTDOWN_OWNERSHIP:
      return component == FlightComponent::PRESENTATION_OWNERSHIP ||
             component == FlightComponent::SHUTDOWN_OWNER_ADMISSION ||
             component == FlightComponent::OUTPUT_SLOT ||
             component == FlightComponent::SDR_OUTPUT_LIFECYCLE ||
             component == FlightComponent::GUI_OUTPUT_LIFECYCLE ||
             (component == FlightComponent::VULKAN_COMMAND &&
              (event == FlightEvent::COMPLETE || event == FlightEvent::RETIRE ||
               event == FlightEvent::FREE)) ||
             (component == FlightComponent::RUNTIME && reason >= 250 && reason <= 263) ||
             (component == FlightComponent::WAYLAND_PRESENT &&
              (reason == 0 || (reason >= 100 && reason <= 122) ||
               (reason >= 270 && reason <= 289)));
    case FlightRecorderProfile::SLOT_ADMISSION:
      return FlightRecorderProfileAllows(FlightRecorderProfile::VULKAN_PRESENTATION, component,
                                         event, reason) ||
             component == FlightComponent::GUI_ONLY_PQ_HANDOFF ||
             component == FlightComponent::RUNTIME ||
             component == FlightComponent::VIDEO_OUTPUT_AUTHORITY ||
             component == FlightComponent::DECODER ||
             component == FlightComponent::PLAYBACK_CONTROL ||
             component == FlightComponent::OUTPUT_ENVIRONMENT ||
             component == FlightComponent::RENDER_MANAGER;
    case FlightRecorderProfile::OWNER_PROGRESS:
      return false; // Handled before the other profiles' common reject retention.
    case FlightRecorderProfile::RENDERER_COMPARISON:
      return false; // Handled by the bounded common/backend allowlist above.
    case FlightRecorderProfile::GUI_NAVIGATION:
      return false; // Handled by the dedicated sparse causal-chain allowlist above.
    case FlightRecorderProfile::VIDEO_QUALIFICATION:
      return false; // Handled by the bounded video-qualification allowlist above.
    case FlightRecorderProfile::AV_STARTUP_QUALIFICATION:
      return false; // Handled by the AV/video allowlist and audio reason policy above.
    case FlightRecorderProfile::GUI_CAUSALITY:
      return false; // Handled by the dedicated GUI/application causality allowlist above.
    case FlightRecorderProfile::APPLICATION_LATENCY:
      return false; // Handled by the selective application-latency allowlist above.
    case FlightRecorderProfile::DATABASE_PERFORMANCE:
      return component == FlightComponent::DATABASE_PERFORMANCE && event == FlightEvent::STATE &&
             (reason == static_cast<uint16_t>(FlightDatabasePerformanceReason::OPERATION_SUMMARY) ||
              reason == static_cast<uint16_t>(FlightDatabasePerformanceReason::QUERY_SUMMARY) ||
              reason == static_cast<uint16_t>(FlightDatabasePerformanceReason::SQLITE_COUNTER_SUMMARY) ||
              reason == static_cast<uint16_t>(FlightDatabasePerformanceReason::RESULT_LIFETIME_SUMMARY) ||
              reason == static_cast<uint16_t>(FlightDatabasePerformanceReason::QUERY_DETAIL_SUMMARY) ||
              reason == FLIGHT_PERFORMANCE_AGGREGATION_STATUS_REASON);
    case FlightRecorderProfile::MEMORY_PERFORMANCE:
      return component == FlightComponent::MEMORY_PERFORMANCE && event == FlightEvent::STATE &&
             (reason == static_cast<uint16_t>(FlightMemoryPerformanceReason::FILE_ITEM_LIFETIME_SUMMARY) ||
              reason == static_cast<uint16_t>(FlightMemoryPerformanceReason::FILE_ITEM_COPY_SUMMARY) ||
              reason == static_cast<uint16_t>(FlightMemoryPerformanceReason::MEDIA_TAG_COPY_SUMMARY) ||
              reason == static_cast<uint16_t>(FlightMemoryPerformanceReason::FILE_ITEM_LIST_SUMMARY) ||
              reason == static_cast<uint16_t>(FlightMemoryPerformanceReason::GUI_LIST_ITEM_COPY_SUMMARY) ||
              reason == static_cast<uint16_t>(FlightMemoryPerformanceReason::TEXTURE_LIFECYCLE) ||
              reason == FLIGHT_PERFORMANCE_AGGREGATION_STATUS_REASON);
  }
  return false;
}

uint64_t FlightRecorderMonotonicNowNs() noexcept
{
  return MonotonicNs();
}

uint64_t FlightRecorderMonotonicClockId() noexcept
{
#if defined(CLOCK_MONOTONIC)
  return static_cast<uint64_t>(CLOCK_MONOTONIC);
#else
  return 0;
#endif
}

uint64_t NextFlightDiagnosticIdentity() noexcept
{
  const uint64_t identity = g_diagnosticIdentity.fetch_add(1, std::memory_order_relaxed);
  return identity == 0 ? g_diagnosticIdentity.fetch_add(1, std::memory_order_relaxed) : identity;
}

uint64_t CurrentFlightApplicationIteration() noexcept
{
  return g_applicationIterationIdentity;
}

uint64_t CurrentFlightDiagnosticOpportunityIdentity() noexcept
{
  return g_diagnosticOpportunityIdentity;
}

FlightDiagnosticOpportunityScope::FlightDiagnosticOpportunityScope(uint64_t identity) noexcept
  : m_previous(g_diagnosticOpportunityIdentity)
{
  g_diagnosticOpportunityIdentity = identity;
}

FlightDiagnosticOpportunityScope::~FlightDiagnosticOpportunityScope()
{
  g_diagnosticOpportunityIdentity = m_previous;
}

uint64_t CurrentFlightInputIdentity() noexcept
{
  return g_inputEventIdentity;
}

uint64_t CurrentFlightKeyRepeatOrdinal() noexcept
{
  return g_keyRepeatOrdinal;
}

uint64_t CurrentFlightGuiNavigationMutationIdentity() noexcept
{
  return CurrentFlightGuiNavigationProvenance().mutationIdentity;
}

FlightGuiNavigationProvenance CurrentFlightGuiNavigationProvenance() noexcept
{
  std::lock_guard lock(g_guiNavigationProvenanceMutex);
  return g_guiNavigationProvenance;
}

void SetCurrentFlightGuiNavigationMutationIdentity(uint64_t identity,
                                                   uint64_t inputIdentity,
                                                   uint64_t applicationIteration) noexcept
{
  if (!identity)
    return;
  std::lock_guard lock(g_guiNavigationProvenanceMutex);
  if (g_guiNavigationProvenance.mutationIdentity == identity)
    return;
  const auto previous = g_guiNavigationProvenance;
  g_guiNavigationProvenance.mutationIdentity = identity;
  g_guiNavigationProvenance.inputIdentity = inputIdentity;
  g_guiNavigationProvenance.applicationIteration = applicationIteration;
  g_guiNavigationProvenance.navigationEventWatermark = identity;
  g_guiNavigationProvenance.watermarkInputIdentity = inputIdentity;
  g_guiNavigationProvenance.watermarkApplicationIteration = applicationIteration;
  if (previous.mutationIdentity)
  {
    g_guiNavigationProvenance.coalescedFromMutationIdentity =
        previous.coalescedFromMutationIdentity ? previous.coalescedFromMutationIdentity
                                               : previous.mutationIdentity;
    g_guiNavigationProvenance.coalescedMutationCount = previous.coalescedMutationCount + 1;
  }
  else
  {
    g_guiNavigationProvenance.coalescedFromMutationIdentity = 0;
    g_guiNavigationProvenance.coalescedMutationCount = 0;
  }
}

uint64_t RecordFlightGuiNavigationFocusMutation(uint64_t inputIdentity,
                                               uint64_t applicationIteration,
                                               uint64_t repeatOrdinal,
                                               uint64_t actionIdentity,
                                               int64_t windowId,
                                               int64_t focusBefore,
                                               int64_t focusAfter,
                                               bool handled) noexcept
{
  if (!FlightRecorderIsEnabled() || inputIdentity == 0 || focusBefore == focusAfter)
    return 0;

  auto provenance = CurrentFlightGuiNavigationProvenance();
  uint64_t mutationIdentity = provenance.mutationIdentity;
  if (mutationIdentity == 0 || provenance.inputIdentity != inputIdentity)
  {
    mutationIdentity = NextFlightDiagnosticIdentity();
    SetCurrentFlightGuiNavigationMutationIdentity(mutationIdentity, inputIdentity,
                                                  applicationIteration);
  }

  RecordFlightEvent(
      FlightComponent::GUI_APPLICATION, FlightEvent::STATE, handled ? 1 : 0,
      static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_FOCUS_MUTATION),
      {mutationIdentity, inputIdentity, applicationIteration, repeatOrdinal,
       static_cast<uint64_t>(windowId), static_cast<uint64_t>(focusBefore),
       static_cast<uint64_t>(focusAfter), actionIdentity, handled ? 1ULL : 0ULL,
       0, 0, 0});
  return mutationIdentity;
}

uint64_t CurrentFlightGuiNavigationInputIdentity() noexcept
{
  return CurrentFlightGuiNavigationProvenance().inputIdentity;
}

uint64_t CurrentFlightGuiNavigationApplicationIteration() noexcept
{
  return CurrentFlightGuiNavigationProvenance().applicationIteration;
}

void ClearCurrentFlightGuiNavigationProvenance() noexcept
{
  std::lock_guard lock(g_guiNavigationProvenanceMutex);
  g_guiNavigationProvenance = {};
}

void ClearCurrentFlightGuiNavigationProvenanceIfMatches(uint64_t mutationIdentity) noexcept
{
  if (!mutationIdentity)
    return;
  std::lock_guard lock(g_guiNavigationProvenanceMutex);
  if (g_guiNavigationProvenance.mutationIdentity == mutationIdentity)
  {
    g_guiNavigationProvenance.mutationIdentity = 0;
    g_guiNavigationProvenance.inputIdentity = 0;
    g_guiNavigationProvenance.applicationIteration = 0;
    g_guiNavigationProvenance.coalescedFromMutationIdentity = 0;
    g_guiNavigationProvenance.coalescedMutationCount = 0;
  }
}

bool ShouldRecordFlightGuiNavigationSample(
    FlightGuiNavigationTraceStage stage, uint64_t navigationEventWatermark) noexcept
{
  // Production call sites gate this sampler with FlightGuiNavigationSnapshotTraceEnabled()
  // before reaching it. Keep the bounded sampler independent of recorder initialization so
  // its unit test cannot initialize the parent's once-only recorder before forked profile tests.
  if (!navigationEventWatermark)
    return false;
  const auto index = static_cast<std::size_t>(stage);
  if (index >= g_guiNavigationSampleState.size())
    return false;
  auto& state = g_guiNavigationSampleState[index];
  if (state.watermark != navigationEventWatermark)
  {
    state.watermark = navigationEventWatermark;
    state.remaining = 8;
  }
  if (!state.remaining)
    return false;
  --state.remaining;
  return true;
}

bool ShouldRecordFlightGuiNavigationSnapshotSample(
    FlightGuiNavigationTraceStage stage,
    const FlightGuiNavigationSnapshotIdentity& identity) noexcept
{
  if (!FlightGuiNavigationSnapshotTraceEnabled() || !identity.IsValid())
    return false;
  const auto index = static_cast<std::size_t>(stage);
  if (index >= g_guiNavigationSnapshotSampleState.size())
    return false;
  auto& state = g_guiNavigationSnapshotSampleState[index];

  // Once this immutable snapshot exhausts its stage budget, repeated frames take this
  // thread-local fast path: no tracker lookup, mutex, allocation, or recorder write.
  if (state.watermark == identity.navigationEventWatermark)
  {
    if (!state.hasSelectedIdentity || state.selectedIdentity != identity || !state.remaining)
      return false;
    --state.remaining;
    return true;
  }

  state = {};
  state.watermark = identity.navigationEventWatermark;
  if (!FlightGuiNavigationSnapshotTraceEnabled())
    return false;
  if (!State().guiNavigationSnapshots.SelectedForWatermark(
          identity.navigationEventWatermark, state.selectedIdentity))
    return false;
  state.hasSelectedIdentity = true;
  state.remaining = 8;
  if (state.selectedIdentity != identity)
    return false;
  --state.remaining;
  return true;
}

FlightGuiNavigationSnapshotSelection FlightGuiNavigationSnapshotTracker::Select(
    const FlightGuiNavigationSnapshotIdentity& identity,
    FlightGuiNavigationSnapshotIdentity* previous) noexcept
{
  if (!identity.IsValid())
    return FlightGuiNavigationSnapshotSelection::INVALID;
  std::lock_guard lock(m_writeMutex);
  const std::size_t start = identity.navigationEventWatermark % m_snapshots.size();
  SnapshotEntry* available{};
  for (std::size_t offset = 0; offset < m_snapshots.size(); ++offset)
  {
    auto& entry = m_snapshots[(start + offset) % m_snapshots.size()];
    const uint8_t state = entry.state.load(std::memory_order_acquire);
    if (state == 0)
    {
      if (!available)
        available = &entry;
      break;
    }
    if (state != 2)
      continue;
    if (entry.identity.navigationEventWatermark != identity.navigationEventWatermark)
      continue;
    if (entry.identity == identity)
      return FlightGuiNavigationSnapshotSelection::ALREADY_SELECTED;
    if (previous)
      *previous = entry.identity;
    return FlightGuiNavigationSnapshotSelection::ADVANCED;
  }
  if (!available)
    return FlightGuiNavigationSnapshotSelection::CAPACITY_EXHAUSTED;
  available->state.store(1, std::memory_order_relaxed);
  available->identity = identity;
  available->state.store(2, std::memory_order_release);
  return FlightGuiNavigationSnapshotSelection::SELECTED;
}

bool FlightGuiNavigationSnapshotTracker::IsSelected(
    const FlightGuiNavigationSnapshotIdentity& identity) const noexcept
{
  if (!identity.IsValid())
    return false;
  const std::size_t start = identity.navigationEventWatermark % m_snapshots.size();
  for (std::size_t offset = 0; offset < m_snapshots.size(); ++offset)
  {
    const auto& entry = m_snapshots[(start + offset) % m_snapshots.size()];
    const uint8_t state = entry.state.load(std::memory_order_acquire);
    if (state == 0)
      return false;
    if (state == 2 && entry.identity.navigationEventWatermark ==
                          identity.navigationEventWatermark)
      return entry.identity == identity;
  }
  return false;
}

bool FlightGuiNavigationSnapshotTracker::SelectedForWatermark(
    uint64_t navigationEventWatermark,
    FlightGuiNavigationSnapshotIdentity& identity) const noexcept
{
  if (!navigationEventWatermark)
    return false;
  const std::size_t start = navigationEventWatermark % m_snapshots.size();
  for (std::size_t offset = 0; offset < m_snapshots.size(); ++offset)
  {
    const auto& entry = m_snapshots[(start + offset) % m_snapshots.size()];
    const uint8_t state = entry.state.load(std::memory_order_acquire);
    if (state == 0)
      return false;
    if (state == 2 && entry.identity.navigationEventWatermark == navigationEventWatermark)
    {
      identity = entry.identity;
      return true;
    }
  }
  return false;
}

void FlightGuiNavigationSnapshotTracker::MarkOutputSubmitted(
    const FlightGuiNavigationSnapshotIdentity& identity) noexcept
{
  if (!identity.IsValid())
    return;
  const std::size_t start = identity.navigationEventWatermark % m_snapshots.size();
  for (std::size_t offset = 0; offset < m_snapshots.size(); ++offset)
  {
    auto& entry = m_snapshots[(start + offset) % m_snapshots.size()];
    const uint8_t state = entry.state.load(std::memory_order_acquire);
    if (state == 0)
      return;
    if (state == 2 && entry.identity.navigationEventWatermark ==
                          identity.navigationEventWatermark)
    {
      if (entry.identity == identity)
        entry.outputSubmitted.store(true, std::memory_order_release);
      return;
    }
  }
}

void FlightGuiNavigationSnapshotTracker::MarkWsiSubmitted(
    const FlightGuiNavigationSnapshotIdentity& identity) noexcept
{
  if (!identity.IsValid())
    return;
  const std::size_t start = identity.navigationEventWatermark % m_snapshots.size();
  for (std::size_t offset = 0; offset < m_snapshots.size(); ++offset)
  {
    auto& entry = m_snapshots[(start + offset) % m_snapshots.size()];
    const uint8_t state = entry.state.load(std::memory_order_acquire);
    if (state == 0)
      return;
    if (state == 2 && entry.identity.navigationEventWatermark ==
                          identity.navigationEventWatermark)
    {
      if (entry.identity == identity)
        entry.wsiSubmitted.store(true, std::memory_order_release);
      return;
    }
  }
}

std::pair<bool, bool> FlightGuiNavigationSnapshotTracker::SubmissionObservations(
    const FlightGuiNavigationSnapshotIdentity& identity) const noexcept
{
  if (!identity.IsValid())
    return {};
  const std::size_t start = identity.navigationEventWatermark % m_snapshots.size();
  for (std::size_t offset = 0; offset < m_snapshots.size(); ++offset)
  {
    const auto& entry = m_snapshots[(start + offset) % m_snapshots.size()];
    const uint8_t state = entry.state.load(std::memory_order_acquire);
    if (state == 0)
      return {};
    if (state == 2 && entry.identity.navigationEventWatermark ==
                          identity.navigationEventWatermark)
      return entry.identity == identity
                 ? std::pair{entry.outputSubmitted.load(std::memory_order_acquire),
                             entry.wsiSubmitted.load(std::memory_order_acquire)}
                 : std::pair{false, false};
  }
  return {};
}

std::size_t FlightGuiNavigationSnapshotTracker::SelectedCount() const noexcept
{
  return std::count_if(m_snapshots.begin(), m_snapshots.end(), [](const auto& entry) {
    return entry.state.load(std::memory_order_acquire) == 2;
  });
}

std::array<uint64_t, 12> MakeFlightGuiOutputSourceCorrelationFacts(
    uint64_t navigationWatermark, uint64_t outputCommandIdentity,
    const FlightGuiTargetResourceIdentity& source,
    const FlightGuiTargetResourceIdentity& output) noexcept
{
  return {navigationWatermark, outputCommandIdentity, source.poolGeneration, source.slot,
          source.slotGeneration, source.targetGeneration, source.imageGeneration,
          source.executionContextGeneration, output.poolGeneration, output.slot,
          output.slotGeneration, output.targetGeneration};
}

std::array<uint64_t, 12> MakeFlightGuiCompositionTargetCorrelationFacts(
    uint64_t navigationWatermark, uint64_t compositionCommandIdentity,
    uint64_t completionToken, const FlightGuiTargetResourceIdentity& destination,
    const FlightGuiNavigationSnapshotIdentity& snapshot) noexcept
{
  return {navigationWatermark, compositionCommandIdentity, completionToken,
          destination.poolGeneration, destination.slot, destination.slotGeneration,
          destination.targetGeneration, destination.imageGeneration,
          destination.executionContextGeneration, snapshot.contentGeneration,
          snapshot.targetGeneration, snapshot.imageGeneration};
}

std::array<uint64_t, 12> MakeFlightGuiCompositionSnapshotCorrelationFacts(
    uint64_t compositionCommandIdentity, uint64_t completionToken,
    const FlightGuiNavigationSnapshotIdentity& snapshot) noexcept
{
  return {snapshot.navigationEventWatermark, compositionCommandIdentity, completionToken,
          snapshot.watermarkInputIdentity, snapshot.watermarkApplicationIteration,
          snapshot.contentGeneration, snapshot.targetPoolGeneration, snapshot.targetSlot,
          snapshot.targetSlotGeneration, snapshot.targetGeneration, snapshot.imageGeneration,
          snapshot.executionContextGeneration};
}

std::array<uint64_t, 12> MakeFlightGuiWsiCorrelationFacts(
    uint64_t feedbackIdentity, const FlightGuiNavigationSnapshotIdentity& snapshot,
    uint64_t surfaceGeneration) noexcept
{
  return {feedbackIdentity, snapshot.navigationEventWatermark,
          snapshot.watermarkInputIdentity, snapshot.watermarkApplicationIteration,
          snapshot.contentGeneration, snapshot.targetPoolGeneration, snapshot.targetSlot,
          snapshot.targetSlotGeneration, snapshot.targetGeneration, snapshot.imageGeneration,
          snapshot.executionContextGeneration, surfaceGeneration};
}

std::array<uint64_t, 12> MakeFlightGuiOutputTargetCorrelationFacts(
    uint64_t navigationWatermark, uint64_t outputCommandIdentity, uint64_t completionToken,
    const FlightGuiTargetResourceIdentity& output) noexcept
{
  return {navigationWatermark, outputCommandIdentity, completionToken, output.poolGeneration,
          output.slot, output.slotGeneration, output.targetGeneration, output.imageGeneration,
          output.executionContextGeneration, 0, 0, 0};
}

std::array<uint64_t, 12> MakeFlightGuiWsiOutputCorrelationFacts(
    uint64_t feedbackIdentity, uint64_t surfaceGeneration,
    const FlightGuiTargetResourceIdentity& output, uint64_t presentSerial,
    uint64_t swapchainGeneration, uint64_t imageIndex, uint64_t imageGeneration) noexcept
{
  return {feedbackIdentity, surfaceGeneration, output.poolGeneration, output.slot,
          output.slotGeneration, output.targetGeneration, output.imageGeneration,
          output.executionContextGeneration, presentSerial, swapchainGeneration, imageIndex,
          imageGeneration};
}

FlightGuiNavigationSnapshotSelection SelectFlightGuiNavigationSnapshot(
    const FlightGuiNavigationSnapshotIdentity& identity,
    FlightGuiNavigationSnapshotIdentity* previous) noexcept
{
  return State().guiNavigationSnapshots.Select(identity, previous);
}

bool IsSelectedFlightGuiNavigationSnapshot(
    const FlightGuiNavigationSnapshotIdentity& identity) noexcept
{
  if (!FlightGuiNavigationSnapshotTraceEnabled())
    return true;
  return State().guiNavigationSnapshots.IsSelected(identity);
}

void MarkFlightGuiNavigationOutputSubmitted(
    const FlightGuiNavigationSnapshotIdentity& identity) noexcept
{
  if (FlightGuiNavigationSnapshotTraceEnabled())
    State().guiNavigationSnapshots.MarkOutputSubmitted(identity);
}

void MarkFlightGuiNavigationWsiSubmitted(
    const FlightGuiNavigationSnapshotIdentity& identity) noexcept
{
  if (FlightGuiNavigationSnapshotTraceEnabled())
    State().guiNavigationSnapshots.MarkWsiSubmitted(identity);
}

std::pair<bool, bool> FlightGuiNavigationSubmissionObservations(
    const FlightGuiNavigationSnapshotIdentity& identity) noexcept
{
  return FlightGuiNavigationSnapshotTraceEnabled()
             ? State().guiNavigationSnapshots.SubmissionObservations(identity)
             : std::pair{false, false};
}

FlightKeyRepeatOrdinalScope::FlightKeyRepeatOrdinalScope(uint64_t ordinal) noexcept
  : m_previous(g_keyRepeatOrdinal)
{
  g_keyRepeatOrdinal = ordinal;
}

FlightKeyRepeatOrdinalScope::~FlightKeyRepeatOrdinalScope()
{
  g_keyRepeatOrdinal = m_previous;
}

FlightApplicationIterationScope::FlightApplicationIterationScope(uint64_t identity) noexcept
  : m_previous(g_applicationIterationIdentity)
{
  g_applicationIterationIdentity = identity;
}

FlightApplicationIterationScope::~FlightApplicationIterationScope()
{
  g_applicationIterationIdentity = m_previous;
}

FlightInputEventScope::FlightInputEventScope(uint64_t identity, uint64_t repeatOrdinal) noexcept
  : m_previous(g_inputEventIdentity),
    m_previousRepeatOrdinal(g_keyRepeatOrdinal)
{
  g_inputEventIdentity = identity;
  g_keyRepeatOrdinal = repeatOrdinal;
}

FlightInputEventScope::~FlightInputEventScope()
{
  g_inputEventIdentity = m_previous;
  g_keyRepeatOrdinal = m_previousRepeatOrdinal;
}

FlightDiagnosticSpan::FlightDiagnosticSpan(FlightGuiPathReason reason,
                                           const std::array<uint64_t, 9>& facts) noexcept
  : m_reason(reason),
    m_active(FlightRecorderIsEnabled())
{
  // The selective profile admits spans at the producer boundary. Other profiles retain
  // their previous per-event storage filtering semantics.
  if (m_active && FlightRecorderProfileIsEnabled(FlightRecorderProfile::APPLICATION_LATENCY))
    m_active = FlightRecorderProfileAllows(FlightRecorderProfile::APPLICATION_LATENCY,
                                           FlightComponent::GUI_APPLICATION,
                                           FlightEvent::SPAN_BEGIN,
                                           static_cast<uint16_t>(m_reason));
  if (!m_active)
    return;
  m_facts[0] = NextFlightDiagnosticIdentity();
  m_facts[1] = CurrentFlightApplicationIteration();
  std::copy(facts.begin(), facts.end(), m_facts.begin() + 2);
  m_startNs = FlightRecorderMonotonicNowNs();
  RecordFlightEvent(FlightComponent::GUI_APPLICATION, FlightEvent::SPAN_BEGIN, 0,
                    static_cast<uint16_t>(m_reason), m_facts);
}

FlightDiagnosticSpan::~FlightDiagnosticSpan()
{
  if (!m_active)
    return;
  const uint64_t endNs = FlightRecorderMonotonicNowNs();
  m_facts[11] = endNs >= m_startNs ? endNs - m_startNs : 0;
  RecordFlightEvent(FlightComponent::GUI_APPLICATION, FlightEvent::SPAN_END, m_result,
                    static_cast<uint16_t>(m_reason), m_facts);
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

bool FlightRecorderProfileIsEnabled(FlightRecorderProfile profile) noexcept
{
  InitializeFlightRecorder();
  const auto& state = State();
  return state.enabled && state.profile == profile;
}

bool FlightRecorderSaturatingAdd(std::atomic<uint64_t>& target, uint64_t value) noexcept
{
  return SaturatingAdd(target, value);
}

bool AccumulateFlightPerformanceAggregate(FlightComponent component,
                                         uint16_t reason,
                                         uint64_t key0,
                                         uint64_t key1,
                                         uint64_t key2,
                                         const std::array<uint64_t, 8>& values,
                                         uint64_t maximum) noexcept
{
  InitializeFlightRecorder();
  auto& recorder = State();
  if (!recorder.enabled ||
      (recorder.profile != FlightRecorderProfile::DATABASE_PERFORMANCE &&
       recorder.profile != FlightRecorderProfile::MEMORY_PERFORMANCE) ||
      !FlightRecorderProfileAllows(recorder.profile, component, FlightEvent::STATE, reason))
    return false;

  const auto start = AggregateHash(component, reason, key0, key1, key2);
  for (std::size_t probe = 0; probe < g_performanceAggregates.size(); ++probe)
  {
    auto& slot = g_performanceAggregates[(start + probe) % g_performanceAggregates.size()];
    uint8_t slotState = slot.state.load(std::memory_order_acquire);
    if (slotState == 0)
    {
      uint8_t expected = 0;
      if (slot.state.compare_exchange_strong(expected, 1, std::memory_order_acq_rel,
                                             std::memory_order_acquire))
      {
        slot.component = static_cast<uint16_t>(component);
        slot.reason = reason;
        slot.keys[0] = key0;
        slot.keys[1] = key1;
        slot.keys[2] = key2;
        slot.state.store(2, std::memory_order_release);
        slotState = 2;
      }
      else
        slotState = expected;
    }
    if (slotState != 2)
      continue;
    if (slot.component != static_cast<uint16_t>(component) || slot.reason != reason ||
        slot.keys[0] != key0 || slot.keys[1] != key1 || slot.keys[2] != key2)
      continue;

    bool saturated = false;
    for (std::size_t i = 0; i < values.size(); ++i)
      saturated |= !SaturatingAdd(slot.values[i], values[i]);
    RaiseMaximum(slot.maximum, maximum);
    if (saturated)
      static_cast<void>(SaturatingAdd(g_performanceAggregateSaturations, 1));
    return true;
  }
  static_cast<void>(SaturatingAdd(g_performanceAggregateOverflows, 1));
  return false;
}

bool FlightGuiNavigationSnapshotTraceEnabled() noexcept
{
  InitializeFlightRecorder();
  const auto& state = State();
  // FULL is a superset and includes the sparse, watermark-bounded navigation causal chain.
  return state.enabled && FlightRecorderProfileIncludesGuiNavigation(state.profile);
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
  if (state.profile == FlightRecorderProfile::APPLICATION_LATENCY &&
      !FlightRecorderProfileAllows(state.profile, component, event, reason))
    return;
  // One counter increment per call: selected + filtered reconstructs total attempts without
  // adding a second atomic operation to the high-frequency recorder path.
  if (!FlightRecorderProfileAllows(state.profile, component, event, reason) ||
      IsRepeatedQualificationObservation(state.profile, component, event, result, reason, facts))
  {
    if (state.durableHeader)
      state.durableHeader->filtered.fetch_add(1, std::memory_order_relaxed);
    else
      state.filtered.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  const uint64_t index =
      state.durableHeader ? state.durableHeader->selected.fetch_add(1, std::memory_order_relaxed)
                          : state.fallbackSelected.fetch_add(1, std::memory_order_relaxed);
  const uint64_t occupancy = std::min<uint64_t>(index + 1, state.capacity);
  if (state.durableHeader)
  {
    uint64_t previous = state.durableHeader->highestOccupancy.load(std::memory_order_relaxed);
    while (previous < occupancy &&
           !state.durableHeader->highestOccupancy.compare_exchange_weak(
               previous, occupancy, std::memory_order_relaxed, std::memory_order_relaxed))
    {
    }
  }
  else
  {
    uint64_t previous = state.highestOccupancy.load(std::memory_order_relaxed);
    while (previous < occupancy &&
           !state.highestOccupancy.compare_exchange_weak(previous, occupancy,
                                                         std::memory_order_relaxed,
                                                         std::memory_order_relaxed))
    {
    }
  }
  uint64_t slotIndex{};
  if (!FlightRecorderBudget::SlotFor(index, state.capacity, slotIndex))
  {
    if (state.durableHeader)
      state.durableHeader->writeFailures.fetch_add(1, std::memory_order_relaxed);
    else
      state.writeFailures.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  auto& record = state.records[slotIndex];
  uint64_t previousStamp = record.stamp.load(std::memory_order_acquire);
  const uint64_t claimedStamp = index * 2 + 1;
  while (true)
  {
    if (previousStamp != UINT64_MAX &&
        ((previousStamp & 1) != 0 || (previousStamp / 2 - 1) >= index))
    {
      if (state.durableHeader)
        state.durableHeader->writeFailures.fetch_add(1, std::memory_order_relaxed);
      else
        state.writeFailures.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    if (record.stamp.compare_exchange_weak(previousStamp, claimedStamp, std::memory_order_acq_rel,
                                           std::memory_order_acquire))
      break;
  }
  if (previousStamp != UINT64_MAX)
  {
    if (state.durableHeader)
      state.durableHeader->overwritten.fetch_add(1, std::memory_order_relaxed);
    else
      state.overwritten.fetch_add(1, std::memory_order_relaxed);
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

bool FlightRecorderProfileAllowsTransition(FlightRecorderProfile profile,
                                           FlightComponent component,
                                           FlightEvent event,
                                           uint16_t reason,
                                           const std::array<uint64_t, 12>& facts,
                                           FlightRecorderTransitionDeduplicator& deduplicator,
                                           std::size_t deduplicationSlot) noexcept
{
  if (!FlightRecorderProfileAllows(profile, component, event, reason))
    return false;

  if (profile != FlightRecorderProfile::OWNER_PROGRESS ||
      component != FlightComponent::OUTPUT_SLOT || event != FlightEvent::SELECT || reason != 208)
    return true;

  // facts[11] is the per-opportunity feedback ID. The other eleven values form the exact
  // source, physical target, candidate/runtime/context, and producer completion identity.
  FlightRecorderTransitionDeduplicator::Key key{};
  std::copy_n(facts.begin(), 11, key.begin());
  return deduplicator.ShouldRecord(deduplicationSlot, key);
}

void RecordFlightEventDeduplicated(FlightRecorderTransitionDeduplicator& deduplicator,
                                   std::size_t deduplicationSlot,
                                   FlightComponent component,
                                   FlightEvent event,
                                   uint16_t result,
                                   uint16_t reason,
                                   const std::array<uint64_t, 12>& facts) noexcept
{
  InitializeFlightRecorder();
  auto& state = State();
  if (!state.enabled ||
      !FlightRecorderProfileAllowsTransition(state.profile, component, event, reason, facts,
                                             deduplicator, deduplicationSlot))
  {
    if (state.enabled)
    {
      if (state.durableHeader)
      {
        state.durableHeader->filtered.fetch_add(1, std::memory_order_relaxed);
      }
      else
      {
        state.filtered.fetch_add(1, std::memory_order_relaxed);
      }
    }
    return;
  }
  RecordFlightEvent(component, event, result, reason, facts);
}

namespace
{
void RecordFrameCpu(FlightVideoStage stage, FlightEvent event, const FlightVideoWorkIdentity& work)
{
  // Select two disjoint host operations. Nested executor spans must not charge CPU twice.
  if ((stage == FlightVideoStage::RENDERER_GRAPH_SUBMIT || stage == FlightVideoStage::PQ_GRAPH_EXECUTE) &&
      work.ticketAuthorityGeneration && work.ticketValue && CAUSAL::Enabled())
    CAUSAL::Record(CAUSAL::FRAME_CPU, event, static_cast<uint16_t>(stage),
        {CurrentFlightApplicationIteration(), work.sourceEpoch, work.sourceSequence,
         work.timelineGeneration, work.ticketAuthorityGeneration, work.ticketValue,
         work.slotIndex, work.slotGeneration, CAUSAL::CpuNs()});
}
} // namespace

FlightVideoSpan::FlightVideoSpan(FlightVideoStage stage, FlightVideoWorkIdentity identity) noexcept
  : FlightVideoSpan(stage, std::optional<FlightVideoWorkIdentity>{identity})
{
}

FlightVideoSpan::FlightVideoSpan(FlightVideoStage stage,
                                 std::optional<FlightVideoWorkIdentity> identity) noexcept
  : m_stage(stage),
    m_identity(identity.value_or(FlightVideoWorkIdentity{})),
    m_active(identity.has_value() && FlightRecorderIsEnabled())
{
  if (m_active)
  {
    RecordFlightEvent(FlightComponent::VIDEO_PRODUCER, FlightEvent::SPAN_BEGIN, 0,
                      static_cast<uint16_t>(m_stage), m_identity.Facts());
    RecordFrameCpu(m_stage, FlightEvent::SPAN_BEGIN, m_identity);
  }
}

FlightVideoSpan::~FlightVideoSpan()
{
  Finish();
}

void FlightVideoSpan::Finish() noexcept
{
  if (!m_active)
    return;
  RecordFrameCpu(m_stage, FlightEvent::SPAN_END, m_identity);
  RecordFlightEvent(FlightComponent::VIDEO_PRODUCER, FlightEvent::SPAN_END, m_result,
                    static_cast<uint16_t>(m_stage), m_identity.Facts());
  m_active = false;
}

FlightVideoTraceScope::FlightVideoTraceScope(FlightVideoWorkIdentity identity) noexcept
  : m_identity(identity),
    m_previous(g_activeVideoTraceScope),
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

std::optional<FlightVideoWorkIdentity> CurrentFlightVideoWorkIdentity() noexcept
{
  if (!g_activeVideoTraceScope)
    return std::nullopt;
  return g_activeVideoTraceScope->m_identity;
}

void RecordFlightVideoLogDuration(uint64_t durationNs) noexcept
{
  if (!g_activeVideoTraceScope)
    return;
  g_activeVideoTraceScope->m_logDurationNs += durationNs;
  ++g_activeVideoTraceScope->m_logCount;
}
} // namespace KODI::UTILS

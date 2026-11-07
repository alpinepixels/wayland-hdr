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
  std::atomic<uint64_t> overwritten{0};
  std::atomic<uint64_t> writeFailures{0};
  uint32_t profile{};
  uint32_t reserved{};
};
static_assert(sizeof(EventRecord) == 136);
static_assert(sizeof(DurableHeader) == 64);
struct Recorder
{
  std::once_flag initOnce;
  std::unique_ptr<EventRecord[]> fallbackRecords;
  EventRecord* records{};
  DurableHeader* durableHeader{};
  std::atomic<uint64_t> fallbackAttempted{0};
  uint64_t capacity{}, session{};
  std::string path;
  std::string sidecarPath;
  bool sidecarRequired{};
  FlightRecorderProfile profile{FlightRecorderProfile::FULL};
  bool profileValid{true};
  std::atomic<uint64_t> overwritten{0};
  std::atomic<uint64_t> writeFailures{0};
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
thread_local uint64_t g_applicationIterationIdentity{};
thread_local uint64_t g_inputEventIdentity{};
thread_local uint64_t g_keyRepeatOrdinal{};
thread_local uint64_t g_diagnosticOpportunityIdentity{};
std::mutex g_guiNavigationProvenanceMutex;
FlightGuiNavigationProvenance g_guiNavigationProvenance;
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
  // A bounded prefix/tail recorder intentionally replaces older tail records. Report that
  // separately from records which could not be committed; otherwise a rolling trace looks
  // like writer loss even when every selected event was successfully written.
  const uint64_t uncommitted =
      attempted > recorded + overwritten ? attempted - recorded - overwritten : 0;
  std::fprintf(
      file,
      "{\"schema\":2,\"session\":%llu,\"capacity\":%llu,\"profile\":\"%s\","
      "\"recorded\":%llu,\"attempted\":%llu,\"overwritten\":%llu,"
      "\"write_failures\":%llu,\"profile_valid\":%s,\"dropped\":%llu,"
      "\"first_sequence\":%llu,"
      "\"last_sequence\":%llu}\n",
      static_cast<unsigned long long>(state.session),
      static_cast<unsigned long long>(state.capacity), FlightRecorderProfileName(state.profile),
      static_cast<unsigned long long>(recorded), static_cast<unsigned long long>(attempted),
      static_cast<unsigned long long>(overwritten), static_cast<unsigned long long>(writeFailures),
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
  state.profile =
      ParseFlightRecorderProfile(profile ? std::string_view{profile} : "FULL", state.profileValid);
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
      state.durableHeader->version = 2;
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
  }
  return "FULL";
}

bool FlightRecorderProfileAllows(FlightRecorderProfile profile,
                                 FlightComponent component,
                                 FlightEvent event,
                                 uint16_t reason) noexcept
{
  if (profile == FlightRecorderProfile::FULL)
    return true;

  // Explicit allowlist: filter before reserving a recorder slot. Do not inherit
  // cross-profile rejection or repeated per-predicate/owner polling events.
  if (profile == FlightRecorderProfile::OWNER_PROGRESS)
  {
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
    if (component == FlightComponent::GUI_APPLICATION)
      return reason == 1 || reason == 2 || reason == 3 || reason == 18 || reason == 19 ||
             reason == 20 || reason == 39 || reason == 40 || reason == 41;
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
             (reason >=
                  static_cast<uint16_t>(FlightRendererComparisonReason::EGL_PRESENT_DECISION) &&
              reason <= static_cast<uint16_t>(
                            FlightRendererComparisonReason::WAYLAND_FEEDBACK_DISCARDED)) ||
             reason == 100 || reason == 101 || reason == 274 || reason == 275 || reason == 308 ||
             reason == 309;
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
    if (component == FlightComponent::WAYLAND_PRESENT && reason == 283)
      return false; // Per-predicate CanPresent detail; reason 271 retains the ordered decision.
    if (component == FlightComponent::GUI_OUTPUT_LIFECYCLE && reason >= 343 && reason <= 347 &&
        event == FlightEvent::STATE)
      return false; // Repeated SDR/VIDEO_GUI owner snapshots; lifecycle transitions remain.
    if (component == FlightComponent::WAYLAND_PRESENT && reason >= 343 && reason <= 347 &&
        event == FlightEvent::STATE)
      return false; // Same numeric range, separate PresentRender owner snapshots.
    if (component == FlightComponent::WAYLAND_PRESENT &&
        ((reason == 270 && event == FlightEvent::STATE) ||
         ((reason == 348 || reason == 349) &&
          (event == FlightEvent::STATE || event == FlightEvent::DEFER))))
      return false; // Predicate/gate polling; callback lifecycle and owner decisions remain.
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
               (reason >= 270 && reason <= 282) || (reason >= 284 && reason <= 349)));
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
    g_guiNavigationProvenance = {};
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
  if (!FlightRecorderProfileAllows(state.profile, component, event, reason))
    return;
  const uint64_t index =
      state.durableHeader ? state.durableHeader->attempted.fetch_add(1, std::memory_order_relaxed)
                          : state.fallbackAttempted.fetch_add(1, std::memory_order_relaxed);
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
    return;
  RecordFlightEvent(component, event, result, reason, facts);
}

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

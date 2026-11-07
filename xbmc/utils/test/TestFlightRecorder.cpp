#include "utils/FlightRecorder.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#if defined(__unix__) || defined(__APPLE__)
#include <csignal>
#include <cstring>

#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace
{
uint64_t MeasureRecorderCalls(bool enabled, const std::string& path)
{
  int pipeFds[2]{};
  if (pipe(pipeFds) != 0)
    return 0;
  const pid_t child = fork();
  if (child == 0)
  {
    close(pipeFds[0]);
    if (enabled)
    {
      setenv("KODI_VULKAN_FLIGHT_RECORDER", path.c_str(), 1);
      setenv("KODI_VULKAN_FLIGHT_RECORDER_EVENTS", "12001", 1);
      setenv("KODI_VULKAN_FLIGHT_PROFILE", "FULL", 1);
    }
    else
      unsetenv("KODI_VULKAN_FLIGHT_RECORDER");
    KODI::UTILS::RecordFlightEvent(KODI::UTILS::FlightComponent::RUNTIME,
                                   KODI::UTILS::FlightEvent::STATE, 1, 0);
    constexpr uint64_t count = 12000;
    constexpr std::array components{
        KODI::UTILS::FlightComponent::RENDER_MANAGER,
        KODI::UTILS::FlightComponent::VIDEO_RENDERER,
        KODI::UTILS::FlightComponent::COMPOSITION,
        KODI::UTILS::FlightComponent::OUTPUT_SLOT,
        KODI::UTILS::FlightComponent::VULKAN_OUTPUT,
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
        KODI::UTILS::FlightComponent::AUDIO_CLOCK,
        KODI::UTILS::FlightComponent::OUTPUT_ENVIRONMENT,
        KODI::UTILS::FlightComponent::PLAYBACK_CONTROL};
    constexpr std::array events{
        KODI::UTILS::FlightEvent::ADMIT, KODI::UTILS::FlightEvent::SELECT,
        KODI::UTILS::FlightEvent::SUBMIT, KODI::UTILS::FlightEvent::COMPLETE,
        KODI::UTILS::FlightEvent::DEFER, KODI::UTILS::FlightEvent::TRANSFER,
        KODI::UTILS::FlightEvent::REJECT, KODI::UTILS::FlightEvent::STATE};
    const auto start = std::chrono::steady_clock::now();
    for (uint64_t i = 0; i < count; ++i)
    {
      const auto kind = i % components.size();
      KODI::UTILS::RecordFlightEvent(
          components[kind], events[kind], static_cast<uint16_t>(i % 5),
          static_cast<uint16_t>(kind),
          {i, i % 163, 3, i % 7, i % 19, i * 2, i * 3, i * 5,
           i % 11, i % 13, i % 17, i % 23});
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
                             std::chrono::steady_clock::now() - start)
                             .count();
    const uint64_t nsPerEvent = static_cast<uint64_t>(elapsed) / count;
    static_cast<void>(write(pipeFds[1], &nsPerEvent, sizeof(nsPerEvent)));
    close(pipeFds[1]);
    _exit(0);
  }
  close(pipeFds[1]);
  if (child < 0)
  {
    close(pipeFds[0]);
    return 0;
  }
  uint64_t result{};
  const auto bytes = read(pipeFds[0], &result, sizeof(result));
  close(pipeFds[0]);
  int status{};
  if (waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status) != 0 ||
      bytes != static_cast<ssize_t>(sizeof(result)))
    return 0;
  return result;
}
} // namespace

TEST(TestFlightRecorder, MeasuresDisabledAndEnabledEventCallCostInIsolatedChildren)
{
  const std::string path = "/tmp/kodi-flight-overhead-" +
                           std::to_string(static_cast<unsigned long long>(getpid())) + ".jsonl";
  const auto disabled = MeasureRecorderCalls(false, path);
  const auto enabled = MeasureRecorderCalls(true, path);
  ASSERT_GT(disabled, 0U);
  ASSERT_GT(enabled, 0U);
  std::fprintf(stderr, "FLIGHT_RECORDER_OVERHEAD disabled_ns_per_event=%llu "
                       "enabled_ns_per_event=%llu delta_ns_per_event=%lld\n",
               static_cast<unsigned long long>(disabled),
               static_cast<unsigned long long>(enabled),
               static_cast<long long>(enabled) - static_cast<long long>(disabled));
  std::remove(path.c_str());
  std::remove((path + ".flightbin").c_str());
}
#endif

TEST(TestFlightRecorder, BoundedBudgetPreservesUniqueEventIdentityAndCountsLoss)
{
  KODI::UTILS::FlightRecorderBudget budget;
  budget.Configure(3);
  std::array<uint64_t, 3> identities{};
  for (auto& identity : identities)
    ASSERT_TRUE(budget.Reserve(identity));
  EXPECT_EQ((std::array<uint64_t, 3>{0, 1, 2}), identities);
  uint64_t overflowIdentity{};
  EXPECT_FALSE(budget.Reserve(overflowIdentity));
  EXPECT_EQ(3u, overflowIdentity);
  EXPECT_EQ(4u, budget.Reserved());
  EXPECT_EQ(1u, budget.Dropped());
}

TEST(TestFlightRecorder, FocusedProfilesAreStableAndKeepRejectEvidence)
{
  using namespace KODI::UTILS;
  bool valid{};
  EXPECT_EQ(FlightRecorderProfile::CLOCK_CADENCE,
            ParseFlightRecorderProfile("clock_cadence", valid));
  EXPECT_TRUE(valid);
  EXPECT_STREQ("VULKAN_PRESENTATION",
               FlightRecorderProfileName(FlightRecorderProfile::VULKAN_PRESENTATION));
  EXPECT_EQ(FlightRecorderProfile::FULL, ParseFlightRecorderProfile("unknown", valid));
  EXPECT_FALSE(valid);

  EXPECT_TRUE(FlightRecorderProfileAllows(FlightRecorderProfile::CLOCK_CADENCE,
                                          FlightComponent::RENDER_MANAGER,
                                          FlightEvent::SELECT, 10));
  EXPECT_TRUE(FlightRecorderProfileAllows(FlightRecorderProfile::CLOCK_CADENCE,
                                          FlightComponent::SDR_OUTPUT_LIFECYCLE,
                                          FlightEvent::COMPLETE, 1));
  EXPECT_TRUE(FlightRecorderProfileAllows(FlightRecorderProfile::CLOCK_CADENCE,
                                          FlightComponent::PQ_GUI_COORDINATOR,
                                          FlightEvent::STATE, 13));
  EXPECT_TRUE(FlightRecorderProfileAllows(FlightRecorderProfile::CLOCK_CADENCE,
                                          FlightComponent::RESOURCE_ADMISSION,
                                          FlightEvent::DEFER, 3));
  EXPECT_FALSE(FlightRecorderProfileAllows(FlightRecorderProfile::CLOCK_CADENCE,
                                           FlightComponent::GUI_APPLICATION,
                                           FlightEvent::SPAN_BEGIN, 4));
  EXPECT_TRUE(FlightRecorderProfileAllows(FlightRecorderProfile::SHUTDOWN_OWNERSHIP,
                                          FlightComponent::RUNTIME,
                                          FlightEvent::REJECT, 1));
  EXPECT_FALSE(FlightRecorderProfileAllows(FlightRecorderProfile::VULKAN_PRESENTATION,
                                           FlightComponent::WAYLAND_PRESENT,
                                           FlightEvent::STATE, 283));
  EXPECT_TRUE(FlightRecorderProfileAllows(FlightRecorderProfile::VULKAN_PRESENTATION,
                                          FlightComponent::WAYLAND_PRESENT,
                                          FlightEvent::STATE, 271));
  EXPECT_TRUE(FlightRecorderProfileAllows(FlightRecorderProfile::VULKAN_PRESENTATION,
                                          FlightComponent::SDR_OUTPUT_LIFECYCLE,
                                          FlightEvent::COMPLETE, 1));
  EXPECT_TRUE(FlightRecorderProfileAllows(FlightRecorderProfile::VULKAN_PRESENTATION,
                                          FlightComponent::PQ_GUI_COORDINATOR,
                                          FlightEvent::STATE, 13));
  EXPECT_TRUE(FlightRecorderProfileAllows(FlightRecorderProfile::VULKAN_PRESENTATION,
                                          FlightComponent::RESOURCE_ADMISSION,
                                          FlightEvent::DEFER, 3));
  EXPECT_TRUE(FlightRecorderProfileAllows(FlightRecorderProfile::FULL,
                                          FlightComponent::GUI_APPLICATION,
                                          FlightEvent::SPAN_BEGIN, 4));
}

TEST(TestFlightRecorder, RendererComparisonProfileKeepsCommonAndBackendBoundaries)
{
  using namespace KODI::UTILS;
  bool valid = false;
  EXPECT_EQ(FlightRecorderProfile::RENDERER_COMPARISON,
            ParseFlightRecorderProfile("renderer_comparison", valid));
  EXPECT_TRUE(valid);
  EXPECT_STREQ("RENDERER_COMPARISON",
               FlightRecorderProfileName(FlightRecorderProfile::RENDERER_COMPARISON));
  const auto allows = [](FlightComponent c, FlightEvent e, uint16_t r)
  { return FlightRecorderProfileAllows(FlightRecorderProfile::RENDERER_COMPARISON, c, e, r); };
  EXPECT_TRUE(allows(FlightComponent::RENDER_MANAGER, FlightEvent::SPAN_BEGIN, 360));
  EXPECT_TRUE(allows(FlightComponent::RENDER_MANAGER, FlightEvent::SPAN_END, 361));
  EXPECT_TRUE(allows(FlightComponent::RENDER_MANAGER, FlightEvent::STATE, 31));
  EXPECT_FALSE(allows(FlightComponent::RENDER_MANAGER, FlightEvent::SPAN_BEGIN, 31));
  EXPECT_FALSE(allows(FlightComponent::RENDER_MANAGER, FlightEvent::STATE, 366));
  EXPECT_TRUE(allows(FlightComponent::RENDER_MANAGER, FlightEvent::STATE, 269));
  EXPECT_TRUE(allows(FlightComponent::RENDER_MANAGER, FlightEvent::STATE, 300));
  EXPECT_TRUE(allows(FlightComponent::RENDER_MANAGER, FlightEvent::SPAN_BEGIN, 301));
  EXPECT_TRUE(allows(FlightComponent::RENDER_MANAGER, FlightEvent::SPAN_END, 301));
  EXPECT_TRUE(allows(FlightComponent::RENDER_MANAGER, FlightEvent::STATE, 302));
  EXPECT_TRUE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::SPAN_BEGIN, 2));
  EXPECT_TRUE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::SPAN_BEGIN, 41));
  EXPECT_TRUE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::SPAN_END, 41));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::ADMIT, 362));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::COMPLETE, 364));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::REJECT, 365));
  EXPECT_TRUE(allows(FlightComponent::VULKAN_COMMAND, FlightEvent::COMPLETE, 4));
  EXPECT_FALSE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::SELECT, 0));
  EXPECT_FALSE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::STATE, 4));

  // A 40-second, 144-Hz comparison budget with sixteen common/backend events per
  // refresh remains far below the recorder's existing four-million-event cap.
  constexpr std::array<std::pair<FlightComponent, FlightEvent>, 16> eventMix{{
      {FlightComponent::GUI_APPLICATION, FlightEvent::SPAN_BEGIN},
      {FlightComponent::GUI_APPLICATION, FlightEvent::SPAN_END},
      {FlightComponent::RENDER_MANAGER, FlightEvent::STATE},
      {FlightComponent::RENDER_MANAGER, FlightEvent::STATE},
      {FlightComponent::RENDER_MANAGER, FlightEvent::STATE},
      {FlightComponent::RENDER_MANAGER, FlightEvent::SPAN_BEGIN},
      {FlightComponent::RENDER_MANAGER, FlightEvent::SPAN_END},
      {FlightComponent::RENDER_MANAGER, FlightEvent::SPAN_BEGIN},
      {FlightComponent::RENDER_MANAGER, FlightEvent::SPAN_END},
      {FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE},
      {FlightComponent::WAYLAND_PRESENT, FlightEvent::ADMIT},
      {FlightComponent::WAYLAND_PRESENT, FlightEvent::COMPLETE},
      {FlightComponent::OUTPUT_SLOT, FlightEvent::SUBMIT},
      {FlightComponent::VULKAN_COMMAND, FlightEvent::SUBMIT},
      {FlightComponent::VULKAN_COMMAND, FlightEvent::COMPLETE},
      {FlightComponent::PQ_GUI_COORDINATOR, FlightEvent::TRANSFER},
  }};
  constexpr std::array<uint16_t, 16> reasons{2, 2, 269, 300, 302, 360, 361, 301, 301,
                                             333, 362, 364, 201, 1, 2, 1};
  std::size_t retained{};
  for (unsigned int refresh = 0; refresh < 40 * 144; ++refresh)
  {
    for (std::size_t i = 0; i < eventMix.size(); ++i)
      retained += allows(eventMix[i].first, eventMix[i].second, reasons[i]);
  }
  EXPECT_EQ(40U * 144U * eventMix.size(), retained);
  EXPECT_LT(retained, 1000000U);
}

TEST(TestFlightRecorder, OwnerProgressProfileKeepsWaitAndFiltersPermitPolls)
{
  using namespace KODI::UTILS;
  bool valid = false;
  EXPECT_EQ(FlightRecorderProfile::OWNER_PROGRESS,
            ParseFlightRecorderProfile("owner_progress", valid));
  EXPECT_TRUE(valid);
  EXPECT_STREQ("OWNER_PROGRESS", FlightRecorderProfileName(FlightRecorderProfile::OWNER_PROGRESS));
  const auto allows = [](FlightComponent c, FlightEvent e, uint16_t r)
  { return FlightRecorderProfileAllows(FlightRecorderProfile::OWNER_PROGRESS, c, e, r); };
  EXPECT_TRUE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::SPAN_BEGIN, 39));
  EXPECT_TRUE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::SPAN_END, 39));
  for (const uint16_t reason : {3, 18, 19, 20})
  {
    EXPECT_TRUE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::SPAN_BEGIN, reason));
    EXPECT_TRUE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::SPAN_END, reason));
  }
  EXPECT_TRUE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::SPAN_BEGIN, 41));
  EXPECT_TRUE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::SPAN_END, 41));
  EXPECT_TRUE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::STATE, 40));
  EXPECT_TRUE(allows(FlightComponent::RENDER_MANAGER, FlightEvent::STATE, 300));
  EXPECT_TRUE(allows(FlightComponent::RENDER_MANAGER, FlightEvent::SPAN_BEGIN, 301));
  EXPECT_TRUE(allows(FlightComponent::RENDER_MANAGER, FlightEvent::SPAN_END, 301));
  EXPECT_TRUE(allows(FlightComponent::RENDER_MANAGER, FlightEvent::STATE, 301));
  EXPECT_TRUE(allows(FlightComponent::RENDER_MANAGER, FlightEvent::STATE, 302));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::COMPLETE, 114));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::ADMIT, 101));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::ADMIT, 115));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::SPAN_BEGIN, 274));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::SPAN_END, 275));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::SUBMIT, 308));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE, 309));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::RETIRE, 116));
  EXPECT_FALSE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::ADMIT, 116));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::DEFER, 113));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::COMPLETE, 0));
  EXPECT_FALSE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::SELECT, 0));
  EXPECT_TRUE(allows(FlightComponent::PQ_GUI_COORDINATOR, FlightEvent::STATE, 7));
  EXPECT_TRUE(allows(FlightComponent::PQ_GUI_COORDINATOR, FlightEvent::STATE, 8));
  EXPECT_TRUE(allows(FlightComponent::PQ_GUI_COORDINATOR, FlightEvent::STATE, 9));
  EXPECT_FALSE(allows(FlightComponent::PQ_GUI_COORDINATOR, FlightEvent::STATE, 3));
  EXPECT_FALSE(allows(FlightComponent::RENDER_MANAGER, FlightEvent::SPAN_END, 11));
  EXPECT_FALSE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE, 297));
  EXPECT_FALSE(allows(FlightComponent::GUI_OUTPUT_LIFECYCLE, FlightEvent::STATE, 343));
  EXPECT_TRUE(allows(FlightComponent::VIDEO_PRODUCER, FlightEvent::STATE, 93));
  EXPECT_TRUE(allows(FlightComponent::VIDEO_PRODUCER, FlightEvent::STATE, 94));
  EXPECT_FALSE(allows(FlightComponent::VIDEO_PRODUCER, FlightEvent::STATE, 92));
}

TEST(TestFlightRecorder, OwnerProgressDeduplicatesOnlyUnchangedExactPqSelection)
{
  using namespace KODI::UTILS;
  FlightRecorderTransitionDeduplicator deduplicator;
  std::array<uint64_t, 12> facts{2, 500, 3, 9, 1, 7, 11, 13, 17, 19, 23, 101};
  EXPECT_TRUE(FlightRecorderProfileAllowsTransition(
      FlightRecorderProfile::OWNER_PROGRESS, FlightComponent::OUTPUT_SLOT,
      FlightEvent::SELECT, 208, facts, deduplicator, 0));

  // Feedback identity changes per opportunity, but the immutable output/source/completion tuple
  // has not. OWNER_PROGRESS keeps one exact selection observation for that tuple.
  facts[11] = 102;
  EXPECT_FALSE(FlightRecorderProfileAllowsTransition(
      FlightRecorderProfile::OWNER_PROGRESS, FlightComponent::OUTPUT_SLOT,
      FlightEvent::SELECT, 208, facts, deduplicator, 0));
  facts[10]++;
  EXPECT_TRUE(FlightRecorderProfileAllowsTransition(
      FlightRecorderProfile::OWNER_PROGRESS, FlightComponent::OUTPUT_SLOT,
      FlightEvent::SELECT, 208, facts, deduplicator, 0));

  // The same production helper preserves repeated records for all pre-existing profiles.
  EXPECT_TRUE(FlightRecorderProfileAllowsTransition(
      FlightRecorderProfile::FULL, FlightComponent::OUTPUT_SLOT, FlightEvent::SELECT,
      208, facts, deduplicator, 1));
  EXPECT_TRUE(FlightRecorderProfileAllowsTransition(
      FlightRecorderProfile::FULL, FlightComponent::OUTPUT_SLOT, FlightEvent::SELECT,
      208, facts, deduplicator, 1));
}

TEST(TestFlightRecorder, OwnerProgressMeasuredBurstFitsFourMillionWithDiagnosticAllowance)
{
  using namespace KODI::UTILS;
  constexpr uint64_t kCapacity = 4'000'000;
  constexpr uint64_t kObservedPeakSecondEvents = 52'191;
  constexpr uint64_t kRenderManagerFrameMoveSnapshots = 11'145;
  constexpr uint64_t kOutputSelectionSnapshots = 1'689;
  constexpr uint64_t kDistinctOutputIdentitiesInPeakSecond = 102;
  constexpr uint64_t kNewDiagnosticAllowancePerSecond = 2'000;
  constexpr uint64_t kCaptureSeconds = 70;

  FlightRecorderBudget budget;
  budget.Configure(kCapacity);
  FlightRecorderTransitionDeduplicator deduplicator;
  uint64_t rawEvents = 0;
  uint64_t reservationFailures = 0;

  const auto emit = [&](FlightComponent component, FlightEvent event, uint16_t reason,
                        uint64_t identity)
  {
    std::array<uint64_t, 12> facts{};
    facts[0] = identity;
    ++rawEvents;
    if (FlightRecorderProfileAllowsTransition(FlightRecorderProfile::OWNER_PROGRESS,
                                              component, event, reason, facts, deduplicator, 0))
    {
      uint64_t index{};
      reservationFailures += !budget.Reserve(index);
    }
  };

  for (uint64_t second = 0; second < kCaptureSeconds; ++second)
  {
    const uint64_t base = second * 1'000'000;
    // Dominant exact family counts from the highest retained one-second interval.
    for (uint64_t i = 0; i < kRenderManagerFrameMoveSnapshots; ++i)
      emit(FlightComponent::RENDER_MANAGER, FlightEvent::SPAN_END, 11, base + 5 + i);
    for (uint64_t i = 0; i < 10'537; ++i)
      emit(FlightComponent::VIDEO_RENDERER, FlightEvent::COMPLETE, 0, base + 20'001 + i);
    for (uint64_t i = 0; i < 11'061; ++i)
      emit(FlightComponent::WAYLAND_PRESENT, FlightEvent::ADMIT, 115, base + 37'000 + i);
    for (uint64_t i = 0; i < 10'976; ++i)
      emit(FlightComponent::WAYLAND_PRESENT, FlightEvent::RETIRE, 116, base + 49'000 + i);
    for (uint64_t i = 0; i < 1'689; ++i)
    {
      const uint64_t identityIndex =
          i * kDistinctOutputIdentitiesInPeakSecond / kOutputSelectionSnapshots;
      std::array<uint64_t, 12> facts{};
      facts[0] = base + identityIndex + 1; // source sequence: stable for repeated selections
      facts[3] = 1;                        // pool generation
      facts[4] = identityIndex % 2;        // target slot
      facts[5] = identityIndex + 1;        // slot generation
      facts[6] = identityIndex + 1;        // target generation
      facts[7] = 3;                        // candidate
      facts[8] = 7;                        // runtime generation
      facts[9] = 9;                        // execution context generation
      facts[10] = identityIndex + 100;     // exact producer completion token
      facts[11] = i + 1;                   // new presentation feedback identity
      ++rawEvents;
      if (FlightRecorderProfileAllowsTransition(
              FlightRecorderProfile::OWNER_PROGRESS, FlightComponent::OUTPUT_SLOT,
              FlightEvent::SELECT, 208, facts, deduplicator, 0))
      {
        uint64_t index{};
        reservationFailures += !budget.Reserve(index);
      }
    }
    // Remaining observed family volume is conservatively represented by a currently accepted
    // composition state event. The additional allowance covers application call-boundary spans
    // retained by OWNER_PROGRESS, plus app wait/wake and PQ lifecycle transitions.
    for (uint64_t i = 0; i < 6'783 + kNewDiagnosticAllowancePerSecond; ++i)
      emit(FlightComponent::COMPOSITION, FlightEvent::STATE, 311, base + 70'000 + i);
  }

  const uint64_t expectedPerSecond = kObservedPeakSecondEvents -
      kRenderManagerFrameMoveSnapshots -
      (kOutputSelectionSnapshots - kDistinctOutputIdentitiesInPeakSecond) +
      kNewDiagnosticAllowancePerSecond;
  const uint64_t expectedRetained = expectedPerSecond * kCaptureSeconds;
  EXPECT_EQ(expectedRetained, budget.Reserved());
  EXPECT_LT(expectedRetained, kCapacity);
  EXPECT_GT(kCapacity - expectedRetained, kCapacity / 4);
  EXPECT_EQ(0U, budget.Dropped());
  EXPECT_EQ(0U, reservationFailures);
  EXPECT_GT(rawEvents, budget.Reserved());
}

TEST(TestFlightRecorder, SlotAdmissionProfileKeepsLineageAndSuppressesOnlyNamedPolls)
{
  using namespace KODI::UTILS;
  bool valid{};
  EXPECT_EQ(FlightRecorderProfile::SLOT_ADMISSION,
            ParseFlightRecorderProfile("slot_admission", valid));
  EXPECT_TRUE(valid);
  EXPECT_STREQ("SLOT_ADMISSION", FlightRecorderProfileName(FlightRecorderProfile::SLOT_ADMISSION));

  const auto allows = [](FlightComponent component, FlightEvent event, uint16_t reason)
  {
    return FlightRecorderProfileAllows(FlightRecorderProfile::SLOT_ADMISSION, component, event,
                                       reason);
  };
  // Exact source, admission, GPU, output, feedback, and resource-lifetime lineage.
  EXPECT_TRUE(allows(FlightComponent::RENDER_MANAGER, FlightEvent::SELECT, 10));
  EXPECT_TRUE(allows(FlightComponent::RENDER_MANAGER, FlightEvent::SUPERSEDE, 10));
  EXPECT_TRUE(allows(FlightComponent::DECODER, FlightEvent::SUBMIT, 0));
  EXPECT_TRUE(allows(FlightComponent::VIDEO_RENDERER, FlightEvent::SUBMIT, 0));
  EXPECT_TRUE(allows(FlightComponent::VIDEO_OUTPUT_AUTHORITY, FlightEvent::TRANSFER, 0));
  EXPECT_TRUE(allows(FlightComponent::RUNTIME, FlightEvent::STATE, 0));
  EXPECT_TRUE(allows(FlightComponent::PLAYBACK_CONTROL, FlightEvent::STATE, 0));
  EXPECT_TRUE(allows(FlightComponent::OUTPUT_ENVIRONMENT, FlightEvent::STATE, 0));
  EXPECT_TRUE(allows(FlightComponent::RESOURCE_ADMISSION, FlightEvent::DEFER, 1));
  EXPECT_TRUE(allows(FlightComponent::OUTPUT_SLOT, FlightEvent::FREE, 0));
  EXPECT_TRUE(allows(FlightComponent::VULKAN_COMMAND, FlightEvent::COMPLETE, 0));
  EXPECT_TRUE(allows(FlightComponent::COMPOSITION, FlightEvent::SUBMIT, 0));
  EXPECT_TRUE(allows(FlightComponent::PQ_GUI_COORDINATOR, FlightEvent::STATE, 13));
  EXPECT_TRUE(allows(FlightComponent::SDR_OUTPUT_LIFECYCLE, FlightEvent::STATE, 101));
  EXPECT_TRUE(allows(FlightComponent::GUI_ONLY_PQ_HANDOFF, FlightEvent::TRANSFER, 1));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::SELECT, 112));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::COMPLETE, 114));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE, 271));

  // High-volume detail is removed without changing other profiles' historical decisions.
  EXPECT_FALSE(allows(FlightComponent::GUI_OUTPUT_LIFECYCLE, FlightEvent::STATE, 343));
  EXPECT_FALSE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE, 344));
  EXPECT_FALSE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE, 270));
  EXPECT_FALSE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::REJECT, 283));
  EXPECT_FALSE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::DEFER, 348));
  EXPECT_FALSE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE, 349));
  EXPECT_FALSE(allows(FlightComponent::VIDEO_DIAGNOSTIC, FlightEvent::STATE, 242));
  EXPECT_FALSE(allows(FlightComponent::VIDEO_PRODUCER, FlightEvent::STATE, 93));
  EXPECT_FALSE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE, 324));

  // Safety events remain retained except reason 283's per-predicate failures, which are
  // represented by the exact call-level reason-271 decision in this profile.
  EXPECT_TRUE(allows(FlightComponent::RUNTIME, FlightEvent::REJECT, 1));
  EXPECT_TRUE(allows(FlightComponent::VIDEO_DIAGNOSTIC, FlightEvent::REJECT, 242));
  EXPECT_TRUE(allows(FlightComponent::OUTPUT_SLOT, FlightEvent::REVOKE, 0));

  // Existing profiles are intentionally unchanged: notably VULKAN_PRESENTATION continues to
  // retain reason-283 REJECT records through the common safety-event rule.
  EXPECT_TRUE(FlightRecorderProfileAllows(FlightRecorderProfile::VULKAN_PRESENTATION,
                                          FlightComponent::WAYLAND_PRESENT,
                                          FlightEvent::REJECT, 283));
  EXPECT_FALSE(FlightRecorderProfileAllows(FlightRecorderProfile::VULKAN_PRESENTATION,
                                           FlightComponent::WAYLAND_PRESENT,
                                           FlightEvent::STATE, 283));
  EXPECT_TRUE(FlightRecorderProfileAllows(FlightRecorderProfile::FULL,
                                          FlightComponent::GUI_OUTPUT_LIFECYCLE,
                                          FlightEvent::STATE, 343));
}

TEST(TestFlightRecorder, RendererComparisonAdmissionUsesExactEventReasonPairs)
{
  using namespace KODI::UTILS;
  const auto allows = [](FlightComponent component, FlightEvent event, uint16_t reason)
  {
    return FlightRecorderProfileAllows(FlightRecorderProfile::RENDERER_COMPARISON, component, event,
                                       reason);
  };
  // Preserve the established VideoPlayer admissions and rejection observations.
  EXPECT_TRUE(allows(FlightComponent::DECODER, FlightEvent::ADMIT, 0));
  EXPECT_TRUE(allows(FlightComponent::DECODER, FlightEvent::REJECT, 99));
  EXPECT_FALSE(allows(FlightComponent::DECODER, FlightEvent::STATE, 0));
  EXPECT_FALSE(allows(FlightComponent::DECODER, FlightEvent::TRANSFER, 1));

  EXPECT_TRUE(allows(FlightComponent::RESOURCE_ADMISSION, FlightEvent::DEFER,
                     static_cast<uint16_t>(FlightResourceAdmissionReason::COMPOSITION_ATTEMPT)));
  EXPECT_TRUE(allows(FlightComponent::RESOURCE_ADMISSION, FlightEvent::DEFER,
                     static_cast<uint16_t>(FlightResourceAdmissionReason::PQ_ATTEMPT)));
  for (uint16_t reason = static_cast<uint16_t>(FlightResourceAdmissionReason::COMPOSITION_TARGET);
       reason <= static_cast<uint16_t>(FlightResourceAdmissionReason::PQ_EXECUTOR); ++reason)
    EXPECT_TRUE(allows(FlightComponent::RESOURCE_ADMISSION, FlightEvent::STATE, reason));
  EXPECT_FALSE(allows(FlightComponent::RESOURCE_ADMISSION, FlightEvent::DEFER, 99));
  EXPECT_FALSE(allows(FlightComponent::RESOURCE_ADMISSION, FlightEvent::STATE, 1));
  EXPECT_FALSE(allows(FlightComponent::RESOURCE_ADMISSION, FlightEvent::SUBMIT, 2));

  // The source-to-command binding and the producer-target lifecycle are useful to the
  // unresolved Vulkan cadence/backlog analysis, but only at their emitted event boundaries.
  EXPECT_TRUE(allows(FlightComponent::COMPOSITION, FlightEvent::STATE, 3));
  EXPECT_FALSE(allows(FlightComponent::COMPOSITION, FlightEvent::STATE, 4));
  EXPECT_TRUE(FlightRecorderProfileAllows(
      FlightRecorderProfile::RENDERER_COMPARISON, FlightComponent::VIDEO_PRODUCER,
      FlightEvent::STATE, static_cast<uint16_t>(FlightProducerTargetReason::RECLAIM_FREE)));
}

TEST(TestFlightRecorder, ComparisonAdmissionCoverageFitsTenSecondFrameBudget)
{
  using namespace KODI::UTILS;
  // Model 60 pictures/s, three admission attempts, two target observations per attempt,
  // and eleven producer-capacity observations per attempt. Existing profile traffic is not
  // included; this is a bounded incremental-corridor estimate, not a whole-flight guarantee.
  std::size_t retained = 0;
  for (unsigned int frame = 0; frame < 10 * 60; ++frame)
  {
    for (unsigned int attempt = 0; attempt < 3; ++attempt)
    {
      for (uint16_t reason = 40; reason <= 50; ++reason)
        retained += FlightRecorderProfileAllows(FlightRecorderProfile::RENDERER_COMPARISON,
                                                FlightComponent::VIDEO_PRODUCER, FlightEvent::STATE,
                                                reason);
      retained += FlightRecorderProfileAllows(
          FlightRecorderProfile::RENDERER_COMPARISON, FlightComponent::RESOURCE_ADMISSION,
          FlightEvent::DEFER,
          static_cast<uint16_t>(FlightResourceAdmissionReason::COMPOSITION_ATTEMPT));
      for (uint16_t reason = 2; reason <= 6; ++reason)
        retained += 2 * FlightRecorderProfileAllows(FlightRecorderProfile::RENDERER_COMPARISON,
                                                    FlightComponent::RESOURCE_ADMISSION,
                                                    FlightEvent::STATE, reason);
    }
  }
  EXPECT_EQ(retained, 39600U);
  EXPECT_LT(retained, 4000000U / 50);
}

TEST(TestFlightRecorder, GuiNavigationProvenanceCrossesOwnersAndOnlyExactMaterializationClearsIt)
{
  using namespace KODI::UTILS;
  ClearCurrentFlightGuiNavigationProvenance();

  std::thread inputOwner([] {
    SetCurrentFlightGuiNavigationMutationIdentity(7001, 8001, 9001);
  });
  inputOwner.join();

  const auto first = CurrentFlightGuiNavigationProvenance();
  EXPECT_EQ(first.mutationIdentity, 7001U);
  EXPECT_EQ(first.inputIdentity, 8001U);
  EXPECT_EQ(first.applicationIteration, 9001U);
  EXPECT_EQ(first.coalescedFromMutationIdentity, 0U);
  EXPECT_EQ(first.coalescedMutationCount, 0U);

  // The application-loop scope belongs to a different owner iteration. It must not erase the
  // semantic mutation waiting to be captured by the GUI snapshot.
  {
    FlightApplicationIterationScope iteration(9002);
    const auto stillPending = CurrentFlightGuiNavigationProvenance();
    EXPECT_EQ(stillPending.mutationIdentity, 7001U);
  }

  SetCurrentFlightGuiNavigationMutationIdentity(7002, 8002, 9002);
  SetCurrentFlightGuiNavigationMutationIdentity(7003, 8003, 9003);
  const auto coalesced = CurrentFlightGuiNavigationProvenance();
  EXPECT_EQ(coalesced.mutationIdentity, 7003U);
  EXPECT_EQ(coalesced.inputIdentity, 8003U);
  EXPECT_EQ(coalesced.applicationIteration, 9003U);
  EXPECT_EQ(coalesced.coalescedFromMutationIdentity, 7001U);
  EXPECT_EQ(coalesced.coalescedMutationCount, 2U);

  // A late completion belonging to an older snapshot cannot erase the newest semantic identity.
  ClearCurrentFlightGuiNavigationProvenanceIfMatches(7001);
  EXPECT_EQ(CurrentFlightGuiNavigationMutationIdentity(), 7003U);
  ClearCurrentFlightGuiNavigationProvenanceIfMatches(7003);
  EXPECT_EQ(CurrentFlightGuiNavigationMutationIdentity(), 0U);
}

TEST(TestFlightRecorder, StateChangeDeduplicatorSuppressesRepeatsAndKeepsIdentityChanges)
{
  KODI::UTILS::FlightRecorderTransitionDeduplicator deduplicator;
  KODI::UTILS::FlightRecorderTransitionDeduplicator::Key emptyState{};

  EXPECT_TRUE(deduplicator.ShouldRecord(0, emptyState));
  EXPECT_FALSE(deduplicator.ShouldRecord(0, emptyState));

  auto newRuntime = emptyState;
  newRuntime[8] = 3;
  EXPECT_TRUE(deduplicator.ShouldRecord(0, newRuntime));
  EXPECT_FALSE(deduplicator.ShouldRecord(0, newRuntime));

  auto candidateAppeared = newRuntime;
  candidateAppeared[0] = 2;
  candidateAppeared[4] = 17;
  EXPECT_TRUE(deduplicator.ShouldRecord(1, candidateAppeared));
  EXPECT_FALSE(deduplicator.ShouldRecord(1, candidateAppeared));

  deduplicator.Reset(0);
  EXPECT_TRUE(deduplicator.ShouldRecord(0, emptyState));
  deduplicator.ResetAll();
  EXPECT_TRUE(deduplicator.ShouldRecord(1, candidateAppeared));
  EXPECT_FALSE(deduplicator.ShouldRecord(KODI::UTILS::FlightRecorderTransitionDeduplicator::
                                             SLOT_COUNT,
                                         candidateAppeared));
}

TEST(TestFlightRecorder, ConcurrentReservationsRemainUniqueAndLossIsExact)
{
  constexpr uint64_t capacity = 1000;
  KODI::UTILS::FlightRecorderBudget budget;
  budget.Configure(capacity);
  std::array<std::atomic<uint8_t>, capacity> seen{};
  std::vector<std::thread> writers;
  for (int t = 0; t < 4; ++t)
  {
    writers.emplace_back(
        [&]
        {
          for (int i = 0; i < 400; ++i)
          {
            uint64_t id{};
            if (budget.Reserve(id))
              seen[id].fetch_add(1, std::memory_order_relaxed);
          }
        });
  }
  for (auto& writer : writers)
    writer.join();
  EXPECT_EQ(1600u, budget.Reserved());
  EXPECT_EQ(600u, budget.Dropped());
  for (const auto& count : seen)
    EXPECT_EQ(1u, count.load(std::memory_order_relaxed));
}

TEST(TestFlightRecorder, BoundedCaptureRetainsPrefixAndLatestTail)
{
  constexpr uint64_t capacity = 6;
  std::array<uint64_t, 9> slots{};
  for (uint64_t sequence = 0; sequence < slots.size(); ++sequence)
    ASSERT_TRUE(KODI::UTILS::FlightRecorderBudget::SlotFor(sequence, capacity, slots[sequence]));
  EXPECT_EQ((std::array<uint64_t, 9>{0, 1, 2, 3, 4, 5, 3, 4, 5}), slots);
}

#if defined(__unix__) || defined(__APPLE__)
TEST(TestFlightRecorder, FocusedProfileFiltersBeforeReservationAndPreservesCriticalReject)
{
  const std::string path = "/tmp/kodi-flight-profile-" +
                           std::to_string(static_cast<unsigned long long>(getpid())) + ".jsonl";
  std::remove(path.c_str());
  std::remove((path + ".flightbin").c_str());
  const pid_t child = fork();
  ASSERT_GE(child, 0);
  if (child == 0)
  {
    setenv("KODI_VULKAN_FLIGHT_RECORDER", path.c_str(), 1);
    setenv("KODI_VULKAN_FLIGHT_RECORDER_EVENTS", "8", 1);
    setenv("KODI_VULKAN_FLIGHT_PROFILE", "CLOCK_CADENCE", 1);
    using namespace KODI::UTILS;
    RecordFlightEvent(FlightComponent::RENDER_MANAGER, FlightEvent::SELECT, 1, 10);
    RecordFlightEvent(FlightComponent::GUI_APPLICATION, FlightEvent::SPAN_BEGIN, 0, 4);
    RecordFlightEvent(FlightComponent::RUNTIME, FlightEvent::REJECT, 2, 37);
    RecordFlightEvent(FlightComponent::AUDIO_CLOCK, FlightEvent::STATE, 1, 0);
    _exit(0);
  }

  int status{};
  ASSERT_EQ(waitpid(child, &status, 0), child);
  ASSERT_TRUE(WIFEXITED(status));
  ASSERT_EQ(WEXITSTATUS(status), 0);
  std::ifstream input(path + ".flightbin", std::ios::binary);
  ASSERT_TRUE(input.good());
  std::array<char, 64 + 8 * 136> bytes{};
  input.read(bytes.data(), bytes.size());
  ASSERT_EQ(static_cast<std::streamsize>(bytes.size()), input.gcount());
  uint32_t version{}, profile{};
  uint64_t capacity{}, attempted{};
  std::memcpy(&version, bytes.data() + 8, sizeof(version));
  std::memcpy(&capacity, bytes.data() + 16, sizeof(capacity));
  std::memcpy(&attempted, bytes.data() + 32, sizeof(attempted));
  std::memcpy(&profile, bytes.data() + 56, sizeof(profile));
  EXPECT_EQ(2u, version);
  EXPECT_EQ(8u, capacity);
  EXPECT_EQ(3u, attempted);
  EXPECT_EQ(static_cast<uint32_t>(KODI::UTILS::FlightRecorderProfile::CLOCK_CADENCE), profile);
  std::vector<uint16_t> components;
  for (std::size_t slot = 0; slot < 8; ++slot)
  {
    const std::size_t offset = 64 + slot * 136;
    uint64_t stamp{};
    std::memcpy(&stamp, bytes.data() + offset + 128, sizeof(stamp));
    if (stamp != UINT64_MAX && (stamp & 1) == 0)
    {
      uint16_t component{};
      std::memcpy(&component, bytes.data() + offset + 24, sizeof(component));
      components.push_back(component);
    }
  }
  EXPECT_EQ(3U, components.size());
  EXPECT_EQ(static_cast<uint16_t>(KODI::UTILS::FlightComponent::RENDER_MANAGER), components[0]);
  EXPECT_EQ(static_cast<uint16_t>(KODI::UTILS::FlightComponent::RUNTIME), components[1]);
  EXPECT_EQ(static_cast<uint16_t>(KODI::UTILS::FlightComponent::AUDIO_CLOCK), components[2]);
  std::remove(path.c_str());
  std::remove((path + ".flightbin").c_str());
}

TEST(TestFlightRecorder, ExplicitSidecarPathIsUsedAndCanBeRecovered)
{
  const std::string basePath = "/tmp/kodi-flight-recorder-sidecar-" +
                               std::to_string(static_cast<unsigned long long>(getpid())) + ".jsonl";
  const std::string sidecarPath = basePath + ".private.flightbin";
  std::remove(basePath.c_str());
  std::remove(sidecarPath.c_str());

  const pid_t child = fork();
  ASSERT_GE(child, 0);
  if (child == 0)
  {
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_RECORDER", basePath.c_str(), 1));
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_RECORDER_SIDECAR", sidecarPath.c_str(), 1));
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_RECORDER_REQUIRE_SIDECAR", "1", 1));
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_RECORDER_EVENTS", "4", 1));
    execl("/proc/self/exe", "kodi-test", "--flight-recorder-sidecar-test-child",
          static_cast<char*>(nullptr));
    _exit(127);
  }

  int childStatus{};
  ASSERT_EQ(child, waitpid(child, &childStatus, 0));
  ASSERT_TRUE(WIFEXITED(childStatus));
  ASSERT_EQ(0, WEXITSTATUS(childStatus));
  EXPECT_TRUE(std::ifstream(basePath).good());
  std::ifstream input(sidecarPath, std::ios::binary);
  ASSERT_TRUE(input.good());
  std::array<char, 64 + 4 * 136> bytes{};
  input.read(bytes.data(), bytes.size());
  ASSERT_EQ(static_cast<std::streamsize>(bytes.size()), input.gcount());
  EXPECT_EQ(std::string_view("KODIFLT1", 8), std::string_view(bytes.data(), 8));
  uint64_t capacity{}, attempted{};
  std::memcpy(&capacity, bytes.data() + 16, sizeof(capacity));
  std::memcpy(&attempted, bytes.data() + 32, sizeof(attempted));
  EXPECT_EQ(4u, capacity);
  EXPECT_EQ(1u, attempted);

  std::remove(basePath.c_str());
  std::remove(sidecarPath.c_str());
  std::remove((basePath + ".flightbin").c_str());
}

TEST(TestFlightRecorder, RequiredSidecarFailureDoesNotSilentlyUseHeapFallback)
{
  const std::string basePath = "/tmp/kodi-flight-recorder-required-sidecar-" +
                               std::to_string(static_cast<unsigned long long>(getpid())) + ".jsonl";
  const std::string sidecarPath = basePath + ".missing/sidecar.flightbin";
  std::remove(basePath.c_str());
  const pid_t child = fork();
  ASSERT_GE(child, 0);
  if (child == 0)
  {
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_RECORDER", basePath.c_str(), 1));
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_RECORDER_SIDECAR", sidecarPath.c_str(), 1));
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_RECORDER_REQUIRE_SIDECAR", "1", 1));
    execl("/proc/self/exe", "kodi-test", "--flight-recorder-required-sidecar-failure-child",
          static_cast<char*>(nullptr));
    _exit(127);
  }
  int childStatus{};
  ASSERT_EQ(child, waitpid(child, &childStatus, 0));
  ASSERT_TRUE(WIFEXITED(childStatus));
  EXPECT_EQ(0, WEXITSTATUS(childStatus));
  EXPECT_FALSE(std::ifstream(basePath).good());
  EXPECT_FALSE(std::ifstream(sidecarPath, std::ios::binary).good());
}

TEST(TestFlightRecorder, AbnormalChildExitLeavesRecoverableOrderedEventsAndLossCount)
{
  const std::string basePath = "/tmp/kodi-flight-recorder-crash-" +
                               std::to_string(static_cast<unsigned long long>(getpid())) + ".jsonl";
  const std::string binaryPath = basePath + ".flightbin";
  std::remove(basePath.c_str());
  std::remove(binaryPath.c_str());

  const pid_t child = fork();
  ASSERT_GE(child, 0);
  if (child == 0)
  {
    rlimit coreLimit{0, 0};
    static_cast<void>(setrlimit(RLIMIT_CORE, &coreLimit));
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_RECORDER", basePath.c_str(), 1));
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_RECORDER_EVENTS", "4", 1));
    KODI::UTILS::InitializeFlightRecorder();
    for (uint64_t sequence = 0; sequence < 8; ++sequence)
    {
      if (sequence == 0)
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::VIDEO_PRODUCER,
            KODI::UTILS::FlightEvent::STATE, 0,
            static_cast<uint16_t>(KODI::UTILS::FlightQueuedPreparationReason::
                                      NO_PRODUCER_CANDIDATE),
            {0, 0, 0, 0, 0, 0, 0, 0, 9, 10, 11, 12});
      else
        KODI::UTILS::RecordFlightEvent(KODI::UTILS::FlightComponent::RUNTIME,
                                       KODI::UTILS::FlightEvent::STATE, 1, 0,
                                       {sequence, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12});
    }
    std::raise(SIGABRT);
    _exit(99);
  }

  int childStatus{};
  ASSERT_EQ(child, waitpid(child, &childStatus, 0));
  ASSERT_TRUE(WIFSIGNALED(childStatus));
  EXPECT_EQ(SIGABRT, WTERMSIG(childStatus));

  std::ifstream input(binaryPath, std::ios::binary);
  ASSERT_TRUE(input.good());
  std::array<char, 64 + 4 * 136> bytes{};
  input.read(bytes.data(), bytes.size());
  ASSERT_EQ(static_cast<std::streamsize>(bytes.size()), input.gcount());
  EXPECT_EQ(std::string_view("KODIFLT1", 8), std::string_view(bytes.data(), 8));
  constexpr std::size_t firstRecordOffset = 64;
  uint16_t component{}, event{}, reason{};
  std::memcpy(&component, bytes.data() + firstRecordOffset + 24, sizeof(component));
  std::memcpy(&event, bytes.data() + firstRecordOffset + 26, sizeof(event));
  std::memcpy(&reason, bytes.data() + firstRecordOffset + 30, sizeof(reason));
  EXPECT_EQ(static_cast<uint16_t>(KODI::UTILS::FlightComponent::VIDEO_PRODUCER), component);
  EXPECT_EQ(static_cast<uint16_t>(KODI::UTILS::FlightEvent::STATE), event);
  EXPECT_EQ(static_cast<uint16_t>(KODI::UTILS::FlightQueuedPreparationReason::
                                      NO_PRODUCER_CANDIDATE),
            reason);
  uint64_t runtimeGeneration{}, executionContextGeneration{}, targetGeneration{}, runtimeOwner{};
  std::memcpy(&runtimeGeneration,
              bytes.data() + firstRecordOffset + 32 + 8 * sizeof(uint64_t), sizeof(uint64_t));
  std::memcpy(&executionContextGeneration,
              bytes.data() + firstRecordOffset + 32 + 9 * sizeof(uint64_t), sizeof(uint64_t));
  std::memcpy(&targetGeneration,
              bytes.data() + firstRecordOffset + 32 + 10 * sizeof(uint64_t), sizeof(uint64_t));
  std::memcpy(&runtimeOwner,
              bytes.data() + firstRecordOffset + 32 + 11 * sizeof(uint64_t), sizeof(uint64_t));
  EXPECT_EQ(9u, runtimeGeneration);
  EXPECT_EQ(10u, executionContextGeneration);
  EXPECT_EQ(11u, targetGeneration);
  EXPECT_EQ(12u, runtimeOwner);
  uint64_t attempted{};
  std::memcpy(&attempted, bytes.data() + 32, sizeof(attempted));
  EXPECT_EQ(8u, attempted);

  std::vector<uint64_t> recovered;
  for (std::size_t slot = 0; slot < 4; ++slot)
  {
    const std::size_t offset = firstRecordOffset + slot * 136;
    uint64_t sequence{}, stamp{}, identity{};
    std::memcpy(&sequence, bytes.data() + offset, sizeof(sequence));
    std::memcpy(&identity, bytes.data() + offset + 32, sizeof(identity));
    std::memcpy(&stamp, bytes.data() + offset + 128, sizeof(stamp));
    if (stamp >= 2 && (stamp & 1) == 0 && stamp == sequence * 2 + 2)
    {
      EXPECT_EQ(sequence, identity);
      recovered.push_back(sequence);
    }
  }
  EXPECT_EQ((std::vector<uint64_t>{0, 1, 6, 7}), recovered);
  ASSERT_FALSE(recovered.empty());
  EXPECT_EQ(7u, recovered.back());
  EXPECT_EQ(4u, attempted - recovered.size());
  std::remove(basePath.c_str());
  std::remove(binaryPath.c_str());
}
#endif

TEST(TestFlightRecorder, RendererComparisonGpuTimestampFilterIsExact)
{
  using namespace KODI::UTILS;
  const auto allows = [](FlightComponent component, FlightEvent event, uint16_t reason)
  { return FlightRecorderProfileAllows(FlightRecorderProfile::RENDERER_COMPARISON,
                                      component, event, reason); };
  const auto timestamp = static_cast<uint16_t>(FlightVulkanSubmitReason::GPU_TIMESTAMPS);
  const auto capability =
      static_cast<uint16_t>(FlightVulkanSubmitReason::GPU_TIMESTAMP_CAPABILITY);
  EXPECT_TRUE(allows(FlightComponent::VULKAN_SUBMISSION, FlightEvent::COMPLETE, timestamp));
  EXPECT_TRUE(allows(FlightComponent::VULKAN_SUBMISSION, FlightEvent::STATE, capability));
  EXPECT_FALSE(allows(FlightComponent::VULKAN_SUBMISSION, FlightEvent::SUBMIT,
                      static_cast<uint16_t>(FlightVulkanSubmitReason::HEADER)));
  EXPECT_FALSE(allows(FlightComponent::VULKAN_SUBMISSION, FlightEvent::STATE,
                      static_cast<uint16_t>(FlightVulkanSubmitReason::HEADER)));
  EXPECT_FALSE(allows(FlightComponent::VULKAN_SUBMISSION, FlightEvent::STATE, timestamp));
  EXPECT_FALSE(allows(FlightComponent::VULKAN_SUBMISSION, FlightEvent::COMPLETE, capability));
  EXPECT_FALSE(allows(FlightComponent::LIBPLACEBO_SUBMISSION, FlightEvent::STATE, 1));
  // One capability record per command pool and one result per exact completed command.
  EXPECT_LT(600U * 2U, 4000000U / 40U);
}

TEST(TestFlightRecorder, ComparisonRetainsOnlyEmittedRuntimeOwnershipSnapshots)
{
  using namespace KODI::UTILS;
  for (uint16_t reason = 250; reason <= 256; ++reason)
    EXPECT_TRUE(FlightRecorderProfileAllows(FlightRecorderProfile::RENDERER_COMPARISON,
                                            FlightComponent::RUNTIME, FlightEvent::STATE, reason));
  EXPECT_FALSE(FlightRecorderProfileAllows(FlightRecorderProfile::RENDERER_COMPARISON,
                                           FlightComponent::RUNTIME, FlightEvent::STATE, 257));
  EXPECT_FALSE(FlightRecorderProfileAllows(FlightRecorderProfile::RENDERER_COMPARISON,
                                           FlightComponent::RUNTIME, FlightEvent::STATE, 263));
}

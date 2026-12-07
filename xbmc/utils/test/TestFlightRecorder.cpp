#include "utils/FlightRecorder.h"
#include "utils/FlightOwnerCausality.h"
#include "utils/RenderEligibilityDiagnostics.h"
#include "FileItem.h"
#include "FileItemList.h"
#include "interfaces/python/PythonFlightRecorder.h"

#include <array>
#include <charconv>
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
std::string FlightRecorderTestPath(std::string_view stem)
{
  const char* tempDirectory = std::getenv("TMPDIR");
  std::string path = tempDirectory && *tempDirectory ? tempDirectory : "/tmp";
  if (path.back() != '/')
    path.push_back('/');
  path.append("kodi-flight-");
  path.append(stem);
  path.push_back('-');
  path.append(std::to_string(static_cast<unsigned long long>(getpid())));
  path.append(".jsonl");
  return path;
}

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
      const auto eventKind = i % events.size();
      KODI::UTILS::RecordFlightEvent(
          components[kind], events[eventKind], static_cast<uint16_t>(i % 5),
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
  const std::string path = FlightRecorderTestPath("overhead");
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

TEST(TestFlightRecorder, PerformanceProfilesAreAppendOnlyAndIsolated)
{
  using namespace KODI::UTILS;
  bool valid{};
  EXPECT_EQ(12, static_cast<int>(FlightRecorderProfile::DATABASE_PERFORMANCE));
  EXPECT_EQ(13, static_cast<int>(FlightRecorderProfile::MEMORY_PERFORMANCE));
  EXPECT_EQ(FlightRecorderProfile::DATABASE_PERFORMANCE,
            ParseFlightRecorderProfile("database_performance", valid));
  EXPECT_TRUE(valid);
  EXPECT_STREQ("DATABASE_PERFORMANCE",
               FlightRecorderProfileName(FlightRecorderProfile::DATABASE_PERFORMANCE));
  EXPECT_EQ(FlightRecorderProfile::MEMORY_PERFORMANCE,
            ParseFlightRecorderProfile("MEMORY_PERFORMANCE", valid));
  EXPECT_TRUE(valid);
  EXPECT_STREQ("MEMORY_PERFORMANCE",
               FlightRecorderProfileName(FlightRecorderProfile::MEMORY_PERFORMANCE));

  const auto databaseAllows = [](FlightComponent component, FlightEvent event, uint16_t reason)
  {
    return FlightRecorderProfileAllows(FlightRecorderProfile::DATABASE_PERFORMANCE, component,
                                       event, reason);
  };
  const auto memoryAllows = [](FlightComponent component, FlightEvent event, uint16_t reason)
  {
    return FlightRecorderProfileAllows(FlightRecorderProfile::MEMORY_PERFORMANCE, component,
                                       event, reason);
  };
  EXPECT_TRUE(databaseAllows(FlightComponent::DATABASE_PERFORMANCE, FlightEvent::STATE, 2));
  EXPECT_TRUE(databaseAllows(FlightComponent::DATABASE_PERFORMANCE, FlightEvent::STATE,
                             FLIGHT_PERFORMANCE_AGGREGATION_STATUS_REASON));
  EXPECT_FALSE(databaseAllows(FlightComponent::MEMORY_PERFORMANCE, FlightEvent::STATE, 1));
  EXPECT_FALSE(databaseAllows(FlightComponent::DATABASE_PERFORMANCE, FlightEvent::SUBMIT, 2));
  EXPECT_TRUE(memoryAllows(FlightComponent::MEMORY_PERFORMANCE, FlightEvent::STATE, 1));
  EXPECT_FALSE(memoryAllows(FlightComponent::DATABASE_PERFORMANCE, FlightEvent::STATE, 1));

  // Existing capture profiles retain their original isolated behavior.
  EXPECT_FALSE(FlightRecorderProfileAllows(FlightRecorderProfile::APPLICATION_LATENCY,
                                           FlightComponent::DATABASE_PERFORMANCE,
                                           FlightEvent::STATE, 1));
  EXPECT_TRUE(FlightRecorderProfileAllows(FlightRecorderProfile::FULL,
                                          FlightComponent::DATABASE_PERFORMANCE,
                                          FlightEvent::STATE, 1));
}

TEST(TestFlightRecorder, SqlQueryFamilyFingerprintExcludesLiteralAndCommentPayloads)
{
  using KODI::UTILS::CAUSAL::SqlQueryFamilyFingerprint;
  const auto first = SqlQueryFamilyFingerprint(
      "SELECT title FROM movie WHERE id = 42 AND path = 'private://secret' -- user value\n");
  const auto second = SqlQueryFamilyFingerprint(
      "select title FROM movie WHERE id = 987 AND path = 'different URL' /* comment */");
  EXPECT_EQ(first, second);
  EXPECT_NE(first, SqlQueryFamilyFingerprint("SELECT title FROM episode WHERE id=42"));
}

TEST(TestFlightRecorder, PerformanceAggregateSaturatesAndReportsBoundedOverflow)
{
#if defined(__unix__) || defined(__APPLE__)
  using namespace KODI::UTILS;
  std::atomic<uint64_t> counter{UINT64_MAX - 2};
  EXPECT_TRUE(FlightRecorderSaturatingAdd(counter, 2));
  EXPECT_EQ(UINT64_MAX, counter.load());
  EXPECT_FALSE(FlightRecorderSaturatingAdd(counter, 1));

#if defined(__linux__)
  constexpr const char* childMode = "KODI_TEST_PERFORMANCE_AGGREGATE_CHILD";
  if (const char* mode = std::getenv(childMode); mode && std::strcmp(mode, "1") == 0)
  {
    constexpr uint64_t saturationKey = 0xfee1deadbeef0000ULL;
    ASSERT_TRUE(AccumulateFlightPerformanceAggregate(
        FlightComponent::MEMORY_PERFORMANCE,
        static_cast<uint16_t>(FlightMemoryPerformanceReason::FILE_ITEM_LIFETIME_SUMMARY),
        saturationKey, 17, 19, {1, 0, 0, 0, 0, 0, 0, 0}, 0));
    ASSERT_TRUE(AccumulateFlightPerformanceAggregate(
        FlightComponent::MEMORY_PERFORMANCE,
        static_cast<uint16_t>(FlightMemoryPerformanceReason::FILE_ITEM_LIFETIME_SUMMARY),
        saturationKey, 17, 19, {UINT64_MAX, 0, 0, 0, 0, 0, 0, 0}, 0));

    uint64_t inserted = 0;
    bool reachedCapacity = false;
    for (uint64_t i = 0; i <= FLIGHT_PERFORMANCE_AGGREGATE_CAPACITY; ++i)
    {
      if (!AccumulateFlightPerformanceAggregate(
              FlightComponent::MEMORY_PERFORMANCE,
              static_cast<uint16_t>(FlightMemoryPerformanceReason::FILE_ITEM_LIFETIME_SUMMARY),
              0x100000000ULL + i, 31, 37, {1, 0, 0, 0, 0, 0, 0, 0}, 0))
      {
        reachedCapacity = true;
        break;
      }
      ++inserted;
    }
    EXPECT_GT(inserted, 0);
    EXPECT_TRUE(reachedCapacity);
    return;
  }

  const std::string path = FlightRecorderTestPath("performance-aggregate");
  const pid_t child = fork();
  ASSERT_GE(child, 0);
  if (child == 0)
  {
    setenv("KODI_VULKAN_FLIGHT_RECORDER", path.c_str(), 1);
    setenv("KODI_VULKAN_FLIGHT_RECORDER_EVENTS", "1100", 1);
    setenv("KODI_VULKAN_FLIGHT_PROFILE", "MEMORY_PERFORMANCE", 1);
    setenv(childMode, "1", 1);
    execl("/proc/self/exe", "kodi-test",
          "--gtest_filter=TestFlightRecorder.PerformanceAggregateSaturatesAndReportsBoundedOverflow",
          static_cast<char*>(nullptr));
    _exit(127);
  }
  int status{};
  ASSERT_EQ(child, waitpid(child, &status, 0));
  ASSERT_TRUE(WIFEXITED(status));
  ASSERT_EQ(0, WEXITSTATUS(status));

  std::ifstream trace(path);
  ASSERT_TRUE(trace.good());
  bool sawSaturatedAggregate = false;
  bool sawIncompleteStatus = false;
  std::string line;
  while (std::getline(trace, line))
  {
    if (line.find("\"component\":30") == std::string::npos)
      continue;
    constexpr uint64_t saturationKey = 0xfee1deadbeef0000ULL;
    const std::string saturationFacts =
        "\"facts\":[" + std::to_string(saturationKey) + ",17,19,18446744073709551615";
    if (line.find("\"reason\":1") != std::string::npos &&
        line.find(saturationFacts) != std::string::npos)
      sawSaturatedAggregate = true;
    if (line.find("\"reason\":65535") != std::string::npos &&
        line.find("\"result\":1") != std::string::npos &&
        line.find("\"facts\":[1024,1,1,1024") != std::string::npos)
      sawIncompleteStatus = true;
  }
  EXPECT_TRUE(sawSaturatedAggregate);
  EXPECT_TRUE(sawIncompleteStatus);
  std::remove(path.c_str());
  std::remove((path + ".flightbin").c_str());
#else
  GTEST_SKIP() << "performance aggregate subprocess test requires Linux exec isolation";
#endif
#else
  GTEST_SKIP() << "isolated recorder child test requires POSIX";
#endif
}

TEST(TestFlightRecorder, MemoryProfileAccountsNestedFileItemAndListCopies)
{
#if defined(__linux__)
  using namespace KODI::UTILS;
  constexpr const char* childMode = "KODI_TEST_MEMORY_COPY_ACCOUNTING_CHILD";
  if (const char* mode = std::getenv(childMode); mode && *mode)
  {
    if (std::strcmp(mode, "work") != 0)
      return;
    CFileItem source(std::string_view{"memory://source"}, false);
    CFileItem directCopy(source);
    CFileItem assigned;
    assigned = source;

    CFileItemList originalList;
    originalList.Add(CFileItem(std::string_view{"memory://list-entry"}, false));
    CFileItemList copiedList;
    ASSERT_TRUE(copiedList.Copy(originalList, true));
    ASSERT_EQ(1, copiedList.Size());
    return;
  }

  const auto runChild = [&](const char* mode, const std::string& path)
  {
    std::remove(path.c_str());
    std::remove((path + ".flightbin").c_str());
    const pid_t child = fork();
    if (child == 0)
    {
      setenv("KODI_VULKAN_FLIGHT_RECORDER", path.c_str(), 1);
      setenv("KODI_VULKAN_FLIGHT_RECORDER_EVENTS", "4096", 1);
      setenv("KODI_VULKAN_FLIGHT_PROFILE", "MEMORY_PERFORMANCE", 1);
      setenv(childMode, mode, 1);
      execl("/proc/self/exe", "kodi-test",
            "--gtest_filter=TestFlightRecorder.MemoryProfileAccountsNestedFileItemAndListCopies",
            static_cast<char*>(nullptr));
      _exit(127);
    }
    if (child < 0)
      return false;
    int status{};
    if (waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
      return false;
    return true;
  };

  const std::string baselinePath = FlightRecorderTestPath("memory-copy-baseline");
  const std::string workPath = FlightRecorderTestPath("memory-copy-accounting");
  ASSERT_TRUE(runChild("baseline", baselinePath));
  ASSERT_TRUE(runChild("work", workPath));

  const auto findAggregate = [](const std::string& path, uint64_t reason, uint64_t key0,
                                uint64_t key1)
  {
    std::array<uint64_t, 12> result{};
    std::ifstream trace(path);
    std::string line;
    while (std::getline(trace, line))
    {
      if (line.find("\"component\":30") == std::string::npos)
        continue;
      const std::size_t reasonPosition = line.find("\"reason\":");
      const std::size_t factsPosition = line.find("\"facts\":[");
      if (reasonPosition == std::string::npos || factsPosition == std::string::npos)
        continue;
      uint64_t observedReason{};
      const auto parsedReason = std::from_chars(line.data() + reasonPosition + 9,
                                                line.data() + line.size(), observedReason);
      if (parsedReason.ec != std::errc{} || observedReason != reason)
        continue;
      std::array<uint64_t, 12> facts{};
      std::size_t position = factsPosition + 9;
      bool factsValid = true;
      for (std::size_t i = 0; i < facts.size(); ++i)
      {
        const auto parsedFact = std::from_chars(line.data() + position, line.data() + line.size(),
                                                facts[i]);
        if (parsedFact.ec != std::errc{})
        {
          factsValid = false;
          break;
        }
        position = static_cast<std::size_t>(parsedFact.ptr - line.data());
        if (i + 1 < facts.size())
        {
          if (position >= line.size() || line[position] != ',')
          {
            factsValid = false;
            break;
          }
          ++position;
        }
      }
      if (factsValid && (key0 == UINT64_MAX || facts[0] == key0) &&
          (key1 == UINT64_MAX || facts[1] == key1))
        result = facts;
    }
    return result;
  };

  const auto lifetimeBaseline = findAggregate(
      baselinePath, static_cast<uint16_t>(FlightMemoryPerformanceReason::FILE_ITEM_LIFETIME_SUMMARY),
      0, 0);
  const auto lifetimeWork = findAggregate(
      workPath, static_cast<uint16_t>(FlightMemoryPerformanceReason::FILE_ITEM_LIFETIME_SUMMARY), 0,
      0);
  const auto constructionBaseline = findAggregate(
      baselinePath, static_cast<uint16_t>(FlightMemoryPerformanceReason::FILE_ITEM_COPY_SUMMARY),
      0, 0);
  const auto constructionWork = findAggregate(
      workPath, static_cast<uint16_t>(FlightMemoryPerformanceReason::FILE_ITEM_COPY_SUMMARY), 0, 0);
  const auto assignmentBaseline = findAggregate(
      baselinePath, static_cast<uint16_t>(FlightMemoryPerformanceReason::FILE_ITEM_COPY_SUMMARY),
      1, 0);
  const auto assignmentWork = findAggregate(
      workPath, static_cast<uint16_t>(FlightMemoryPerformanceReason::FILE_ITEM_COPY_SUMMARY), 1, 0);
  const auto listCopyBaseline = findAggregate(
      baselinePath, static_cast<uint16_t>(FlightMemoryPerformanceReason::FILE_ITEM_LIST_SUMMARY), 1,
      1);
  const auto listCopyWork = findAggregate(
      workPath, static_cast<uint16_t>(FlightMemoryPerformanceReason::FILE_ITEM_LIST_SUMMARY), 1, 1);
  const auto listAddBaseline = findAggregate(
      baselinePath, static_cast<uint16_t>(FlightMemoryPerformanceReason::FILE_ITEM_LIST_SUMMARY), 2,
      0);
  const auto listAddWork = findAggregate(
      workPath, static_cast<uint16_t>(FlightMemoryPerformanceReason::FILE_ITEM_LIST_SUMMARY), 2, 0);
  const auto guiCopyBaseline = findAggregate(
      baselinePath, static_cast<uint16_t>(FlightMemoryPerformanceReason::GUI_LIST_ITEM_COPY_SUMMARY),
      0, 0);
  const auto guiCopyWork = findAggregate(
      workPath, static_cast<uint16_t>(FlightMemoryPerformanceReason::GUI_LIST_ITEM_COPY_SUMMARY), 0,
      0);

  EXPECT_GE(lifetimeWork[3], lifetimeBaseline[3] + 8);
  EXPECT_GE(lifetimeWork[4], lifetimeBaseline[4] + 8);
  EXPECT_GE(constructionWork[3], constructionBaseline[3] + 3);
  EXPECT_GE(assignmentWork[3], assignmentBaseline[3] + 5);
  EXPECT_GE(listCopyWork[3], listCopyBaseline[3] + 1);
  EXPECT_GE(listCopyWork[6], listCopyBaseline[6] + 1);
  EXPECT_GE(listAddWork[3], listAddBaseline[3] + 1);
  EXPECT_GE(listAddWork[6], listAddBaseline[6] + 1);
  EXPECT_GE(guiCopyWork[3], guiCopyBaseline[3] + 3);
  EXPECT_GE(guiCopyWork[6], guiCopyBaseline[6] + 3);

  for (const auto& path : {baselinePath, workPath})
  {
    const auto health = findAggregate(path, FLIGHT_PERFORMANCE_AGGREGATION_STATUS_REASON,
                                      UINT64_MAX, UINT64_MAX);
    EXPECT_EQ(1024, health[3]);
    EXPECT_EQ(0, health[1]);
    EXPECT_EQ(0, health[2]);
  }

  for (const auto& path : {baselinePath, workPath})
  {
    std::remove(path.c_str());
    std::remove((path + ".flightbin").c_str());
  }
#else
  GTEST_SKIP() << "isolated memory copy accounting test requires Linux exec isolation";
#endif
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
  EXPECT_EQ(FlightRecorderProfile::FULL, ParseFlightRecorderProfile("", valid));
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

TEST(TestFlightRecorder, FullAndGuiNavigationProfilesRetainNavigationAndCommandStageEvents)
{
  using namespace KODI::UTILS;
  const auto stageReason = static_cast<uint16_t>(
      FlightVulkanSubmitReason::COMMAND_STAGE_ASSOCIATION);
  EXPECT_TRUE(FlightRecorderProfileIncludesGuiNavigation(FlightRecorderProfile::FULL));
  EXPECT_TRUE(FlightRecorderProfileIncludesGuiNavigation(FlightRecorderProfile::GUI_NAVIGATION));
  EXPECT_FALSE(FlightRecorderProfileIncludesGuiNavigation(
      FlightRecorderProfile::VULKAN_PRESENTATION));
  EXPECT_TRUE(FlightRecorderProfileAllows(FlightRecorderProfile::FULL,
                                          FlightComponent::GUI_APPLICATION,
                                          FlightEvent::STATE,
                                          static_cast<uint16_t>(
                                              FlightGuiPathReason::GUI_NAVIGATION_MUTATION)));
  EXPECT_TRUE(FlightRecorderProfileAllows(FlightRecorderProfile::GUI_NAVIGATION,
                                          FlightComponent::VULKAN_SUBMISSION,
                                          FlightEvent::SUBMIT, stageReason));
  EXPECT_TRUE(FlightRecorderProfileAllows(FlightRecorderProfile::GUI_NAVIGATION,
                                          FlightComponent::VULKAN_SUBMISSION,
                                          FlightEvent::REJECT, stageReason));
  EXPECT_FALSE(FlightRecorderProfileAllows(FlightRecorderProfile::OWNER_PROGRESS,
                                           FlightComponent::VULKAN_SUBMISSION,
                                           FlightEvent::SUBMIT, stageReason));
  EXPECT_TRUE(FlightRecorderProfileAllows(FlightRecorderProfile::FULL,
                                          FlightComponent::VULKAN_RESOURCE,
                                          FlightEvent::STATE,
                                          static_cast<uint16_t>(
                                              FlightVulkanResourceReason::LAYOUT_BARRIER)));
  EXPECT_FALSE(FlightRecorderProfileAllows(FlightRecorderProfile::OWNER_PROGRESS,
                                           FlightComponent::VULKAN_RESOURCE,
                                           FlightEvent::STATE,
                                           static_cast<uint16_t>(
                                               FlightVulkanResourceReason::LAYOUT_BARRIER)));
}

TEST(TestFlightRecorder, GuiCausalityProfileKeepsOnlyAssignedInstrumentation)
{
  using namespace KODI::UTILS;
  bool valid{};
  const auto profile = ParseFlightRecorderProfile("gui_causality", valid);
  ASSERT_TRUE(valid);
  EXPECT_EQ(FlightRecorderProfile::GUI_CAUSALITY, profile);
  EXPECT_STREQ("GUI_CAUSALITY", FlightRecorderProfileName(profile));
  EXPECT_TRUE(FlightRecorderProfileAllows(
      profile, FlightComponent::GUI_APPLICATION, FlightEvent::STATE,
      static_cast<uint16_t>(FlightGuiPathReason::GUI_CONTROL_DIRTY_TRANSITION)));
  EXPECT_TRUE(FlightRecorderProfileAllows(
      profile, FlightComponent::GUI_APPLICATION, FlightEvent::STATE,
      static_cast<uint16_t>(FlightGuiPathReason::GUI_RETENTION_ELIGIBILITY)));
  EXPECT_TRUE(FlightRecorderProfileAllows(
      profile, FlightComponent::GUI_APPLICATION, FlightEvent::STATE,
      static_cast<uint16_t>(FlightGuiPathReason::OWNER_WAKE_NOTIFICATION)));
  EXPECT_TRUE(FlightRecorderProfileAllows(
      profile, FlightComponent::GUI_APPLICATION, FlightEvent::STATE,
      static_cast<uint16_t>(FlightGuiPathReason::GUI_DIRTY_INVALIDATION)));
  EXPECT_TRUE(FlightRecorderProfileAllows(profile, FlightComponent::COMPOSITION,
                                          FlightEvent::ADMIT, 310));
  EXPECT_TRUE(FlightRecorderProfileAllows(
      profile, FlightComponent::GUI_APPLICATION, FlightEvent::ADMIT,
      static_cast<uint16_t>(FlightGuiPathReason::APPLICATION_SCHEDULER_ELIGIBILITY)));
  EXPECT_TRUE(FlightRecorderProfileAllows(
      profile, FlightComponent::GUI_APPLICATION, FlightEvent::STATE,
      static_cast<uint16_t>(FlightGuiPathReason::APPLICATION_WAKE_ATTRIBUTION)));
  EXPECT_TRUE(FlightRecorderProfileAllows(
      profile, FlightComponent::GUI_APPLICATION, FlightEvent::SPAN_END,
      static_cast<uint16_t>(FlightGuiPathReason::APPLICATION_OUTPUT_WAIT)));
  EXPECT_TRUE(FlightRecorderProfileAllows(
      profile, FlightComponent::GUI_APPLICATION, FlightEvent::STATE,
      static_cast<uint16_t>(FlightGuiPathReason::APPLICATION_VIDEO_SELECTION_WAIT)));
  EXPECT_TRUE(FlightRecorderProfileAllows(
      profile, FlightComponent::GUI_APPLICATION, FlightEvent::STATE,
      static_cast<uint16_t>(FlightGuiPathReason::GUI_DIALOG_AFTER_RENDER_PROPAGATION)));
  EXPECT_TRUE(FlightRecorderProfileAllows(
      profile, FlightComponent::GUI_APPLICATION, FlightEvent::STATE,
      static_cast<uint16_t>(FlightGuiPathReason::GUI_UNRENDERED_CHECK)));
  EXPECT_TRUE(FlightRecorderProfileAllows(
      profile, FlightComponent::GUI_APPLICATION, FlightEvent::STATE,
      static_cast<uint16_t>(FlightGuiPathReason::GUI_INACTIVE_DIALOG_PROCESS_SUMMARY)));
  EXPECT_FALSE(FlightRecorderProfileAllows(profile, FlightComponent::COMPOSITION,
                                           FlightEvent::SUBMIT, 0));
  EXPECT_FALSE(FlightRecorderProfileAllows(profile, FlightComponent::GUI_APPLICATION,
                                           FlightEvent::SPAN_BEGIN,
                                           static_cast<uint16_t>(FlightGuiPathReason::GUI_WINDOW_PROCESS)));
}

TEST(TestFlightRecorder, ApplicationLatencyProfileIsSelectiveAndCompatible)
{
  using namespace KODI::UTILS;
  bool valid{};
  const auto profile = ParseFlightRecorderProfile("application_latency", valid);
  ASSERT_TRUE(valid);
  EXPECT_EQ(FlightRecorderProfile::APPLICATION_LATENCY, profile);
  EXPECT_STREQ("APPLICATION_LATENCY", FlightRecorderProfileName(profile));

  const auto admits = [profile](FlightComponent component, FlightEvent event, uint16_t reason) {
    return FlightRecorderProfileAllows(profile, component, event, reason);
  };
  EXPECT_TRUE(admits(FlightComponent::GUI_APPLICATION, FlightEvent::SPAN_BEGIN,
                     static_cast<uint16_t>(FlightGuiPathReason::APPLICATION_LOOP)));
  EXPECT_TRUE(admits(FlightComponent::GUI_APPLICATION, FlightEvent::SPAN_END,
                     static_cast<uint16_t>(FlightGuiPathReason::APPLICATION_FRAME_MOVE)));
  for (const auto reason : {82, 83, 97, 106, 107, 108, 109, 110, 111, 112})
  {
    const auto event = reason == 82 ? FlightEvent::SPAN_BEGIN
                       : reason == 83 || reason == 97 ? FlightEvent::ADMIT
                                                      : FlightEvent::STATE;
    EXPECT_TRUE(admits(FlightComponent::GUI_APPLICATION, event, reason));
  }
  for (const auto event : {FlightEvent::ADMIT, FlightEvent::SPAN_BEGIN, FlightEvent::SPAN_END,
                           FlightEvent::COMPLETE})
    EXPECT_TRUE(admits(FlightComponent::GUI_APPLICATION, event, 113));
  EXPECT_FALSE(admits(FlightComponent::GUI_APPLICATION, FlightEvent::STATE, 113));
  EXPECT_TRUE(admits(FlightComponent::GUI_APPLICATION, FlightEvent::STATE, 114));
  EXPECT_FALSE(admits(FlightComponent::GUI_APPLICATION, FlightEvent::SPAN_BEGIN, 114));
  EXPECT_FALSE(admits(FlightComponent::GUI_APPLICATION, FlightEvent::STATE, 105));
  EXPECT_FALSE(admits(FlightComponent::GUI_APPLICATION, FlightEvent::SPAN_BEGIN, 83));
  EXPECT_FALSE(admits(FlightComponent::COMPOSITION, FlightEvent::ADMIT, 1));
  EXPECT_FALSE(admits(FlightComponent::WAYLAND_PRESENT, FlightEvent::COMPLETE, 0));
  EXPECT_FALSE(admits(FlightComponent::PYTHON_LIFECYCLE, FlightEvent::STATE, 1));
  for (const auto reason : {KODI::PYTHON::FLIGHT::Event::GilSlow,
                            KODI::PYTHON::FLIGHT::Event::ApiBatch,
                            KODI::PYTHON::FLIGHT::Event::ApiGilBatch})
    EXPECT_TRUE(admits(FlightComponent::PYTHON_LIFECYCLE, FlightEvent::STATE,
                       static_cast<uint16_t>(reason)));

  // Existing profiles retain their established semantics.
  EXPECT_TRUE(FlightRecorderProfileAllows(FlightRecorderProfile::FULL,
                                          FlightComponent::COMPOSITION,
                                          FlightEvent::ADMIT, 1));
  EXPECT_TRUE(FlightRecorderProfileAllows(FlightRecorderProfile::GUI_CAUSALITY,
                                          FlightComponent::WAYLAND_PRESENT,
                                          FlightEvent::COMPLETE, 0));
}

TEST(TestFlightRecorder, RetentionProbePreservesShortCircuitPredicateState)
{
  using namespace KODI::UTILS;
  RenderEligibilityProbe probe;
  EXPECT_FALSE(probe.Check(true, "scheduled", FlightGuiRetentionPredicate::GUI_SCHEDULED) &&
               probe.Check(false, "unrendered", FlightGuiRetentionPredicate::NO_UNRENDERED_GUI_CHANGES) &&
               probe.Check(true, "backend", FlightGuiRetentionPredicate::BACKEND_RETAINED_COMPOSITE));
  EXPECT_EQ(0x201u, probe.EvaluatedMask());
  EXPECT_EQ(0x1u, probe.PassedMask());
  EXPECT_EQ(static_cast<uint8_t>(FlightGuiRetentionPredicate::NO_UNRENDERED_GUI_CHANGES),
            probe.FirstFailedPredicate());
}

TEST(TestFlightRecorder, ProducerWaitProbeDistinguishesRuntimeAndSchedulerChecks)
{
  using namespace KODI::UTILS;
  RenderEligibilityProbe probe;
  EXPECT_TRUE(probe.Check(true, "runtime-qualified",
                          FlightProducerWaitPredicate::QUALIFIED_RUNTIME_MATCH));
  EXPECT_FALSE(probe.Check(false, "scheduler-refused",
                           FlightProducerWaitPredicate::SCHEDULER_PERMITS_WAIT));
  EXPECT_EQ((uint64_t{1} << 8) | (uint64_t{1} << 9), probe.EvaluatedMask());
  EXPECT_EQ(uint64_t{1} << 8, probe.PassedMask());
  EXPECT_EQ(static_cast<uint8_t>(FlightProducerWaitPredicate::SCHEDULER_PERMITS_WAIT),
            probe.FirstFailedPredicate());
}

#if defined(__unix__) || defined(__APPLE__)
TEST(TestFlightRecorder, MissingProfileSelectsFullInTheRecorderHeader)
{
  using namespace KODI::UTILS;
  const std::string path = FlightRecorderTestPath("default-full-profile");
  const std::string sidecar = path + ".flightbin";
  std::remove(path.c_str());
  std::remove(sidecar.c_str());
  const pid_t child = fork();
  ASSERT_GE(child, 0);
  if (child == 0)
  {
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_RECORDER", path.c_str(), 1));
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_RECORDER_SIDECAR", sidecar.c_str(), 1));
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_RECORDER_EVENTS", "4", 1));
    static_cast<void>(unsetenv("KODI_VULKAN_FLIGHT_PROFILE"));
    execl("/proc/self/exe", "kodi-test", "--flight-recorder-default-profile-test-child",
          static_cast<char*>(nullptr));
    _exit(127);
  }
  int status{};
  ASSERT_EQ(waitpid(child, &status, 0), child);
  ASSERT_TRUE(WIFEXITED(status));
  ASSERT_EQ(WEXITSTATUS(status), 0);
  std::ifstream input(sidecar, std::ios::binary);
  ASSERT_TRUE(input.good());
  std::array<char, 80> bytes{};
  input.read(bytes.data(), bytes.size());
  ASSERT_EQ(static_cast<std::streamsize>(bytes.size()), input.gcount());
  uint32_t profile{}, valid{};
  std::memcpy(&profile, bytes.data() + 72, sizeof(profile));
  std::memcpy(&valid, bytes.data() + 76, sizeof(valid));
  EXPECT_EQ(static_cast<uint32_t>(FlightRecorderProfile::FULL), profile);
  EXPECT_EQ(1U, valid);
  std::remove(path.c_str());
  std::remove(sidecar.c_str());
}
#endif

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
  EXPECT_TRUE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::STATE,
                     static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_KEY_ACTION)));
  EXPECT_TRUE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::STATE,
                     static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_CONTENT)));
  EXPECT_TRUE(allows(FlightComponent::COMPOSITION, FlightEvent::STATE,
                     static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_COMPOSITION)));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::SUBMIT,
                     static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_WSI_PRESENT)));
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

TEST(TestFlightRecorder, GuiNavigationProfileKeepsOnlyTheCorrelatedCausalFamilies)
{
  using namespace KODI::UTILS;
  bool valid = false;
  const auto profile = ParseFlightRecorderProfile("gui_navigation", valid);
  ASSERT_TRUE(valid);
  EXPECT_EQ(FlightRecorderProfile::GUI_NAVIGATION, profile);
  EXPECT_STREQ("GUI_NAVIGATION", FlightRecorderProfileName(profile));
  const auto allows = [profile](FlightComponent component, FlightEvent event, uint16_t reason)
  { return FlightRecorderProfileAllows(profile, component, event, reason); };
  EXPECT_TRUE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::STATE, 23));
  EXPECT_TRUE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::STATE, 42));
  EXPECT_TRUE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::STATE, 43));
  EXPECT_TRUE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::STATE, 26));
  EXPECT_TRUE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::STATE, 50));
  EXPECT_TRUE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::SELECT, 51));
  EXPECT_TRUE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::STATE, 52));
  EXPECT_FALSE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::SUPERSEDE, 52));
  EXPECT_TRUE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::RETIRE, 55));
  EXPECT_TRUE(allows(FlightComponent::COMPOSITION, FlightEvent::STATE, 44));
  EXPECT_TRUE(allows(FlightComponent::COMPOSITION, FlightEvent::SUBMIT, 45));
  EXPECT_TRUE(allows(FlightComponent::COMPOSITION, FlightEvent::STATE, 45));
  EXPECT_TRUE(allows(FlightComponent::COMPOSITION, FlightEvent::COMPLETE, 46));
  EXPECT_TRUE(allows(FlightComponent::COMPOSITION, FlightEvent::STATE, 46));
  EXPECT_TRUE(allows(FlightComponent::VULKAN_OUTPUT, FlightEvent::SUBMIT, 47));
  EXPECT_TRUE(allows(FlightComponent::VULKAN_OUTPUT, FlightEvent::STATE, 47));
  EXPECT_TRUE(allows(FlightComponent::VULKAN_OUTPUT, FlightEvent::COMPLETE, 48));
  EXPECT_TRUE(allows(FlightComponent::VULKAN_OUTPUT, FlightEvent::STATE, 48));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::SUBMIT, 49));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::REJECT, 49));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE, 49));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE, 62));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE, 63));
  EXPECT_TRUE(allows(
      FlightComponent::WAYLAND_PRESENT, FlightEvent::COMPLETE,
      static_cast<uint16_t>(FlightRendererComparisonReason::WAYLAND_FEEDBACK_PRESENTED)));
  EXPECT_TRUE(allows(
      FlightComponent::WAYLAND_PRESENT, FlightEvent::REJECT,
      static_cast<uint16_t>(FlightRendererComparisonReason::WAYLAND_FEEDBACK_DISCARDED)));
  EXPECT_FALSE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE, 364));
  EXPECT_TRUE(allows(FlightComponent::COMPOSITION, FlightEvent::STATE, 56));
  EXPECT_TRUE(allows(FlightComponent::COMPOSITION, FlightEvent::STATE, 57));
  EXPECT_TRUE(allows(FlightComponent::VULKAN_OUTPUT, FlightEvent::STATE, 58));
  EXPECT_TRUE(allows(FlightComponent::VULKAN_OUTPUT, FlightEvent::STATE, 59));
  EXPECT_TRUE(allows(FlightComponent::VULKAN_OUTPUT, FlightEvent::STATE, 60));
  EXPECT_TRUE(allows(FlightComponent::VULKAN_OUTPUT, FlightEvent::STATE, 61));
  EXPECT_TRUE(allows(FlightComponent::VULKAN_OUTPUT, FlightEvent::STATE, 64));
  EXPECT_TRUE(allows(FlightComponent::COMPOSITION, FlightEvent::STATE, 65));
  EXPECT_TRUE(allows(FlightComponent::COMPOSITION, FlightEvent::STATE, 66));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::COMPLETE, 0));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::REJECT, 0));
  EXPECT_FALSE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::SPAN_BEGIN, 4));
  EXPECT_FALSE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::STATE, 25));
  EXPECT_FALSE(allows(FlightComponent::COMPOSITION, FlightEvent::STATE, 3));
  EXPECT_FALSE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::SELECT, 0));
  EXPECT_FALSE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE, 274));
  EXPECT_FALSE(allows(FlightComponent::VULKAN_COMMAND, FlightEvent::SUBMIT, 0));
  EXPECT_FALSE(allows(FlightComponent::RENDER_MANAGER, FlightEvent::SELECT, 10));

  // At most eight records per watermark and stage, plus snapshot selection/advance/retirement.
  // The independent stage quotas are bounded, while the recorder's configured capacity remains
  // the hard limit for the complete capture.
  constexpr std::size_t perWatermark = 163;
  constexpr std::size_t fortySecondFeedback = 40 * 144;
  EXPECT_LT(100 * perWatermark + fortySecondFeedback, 30000U);
}

TEST(TestFlightRecorder, HomeFocusMutationReceivesSnapshotProvenanceWhenRecording)
{
  using namespace KODI::UTILS;
  if (!FlightRecorderIsEnabled())
    GTEST_SKIP() << "run with KODI_VULKAN_FLIGHT_RECORDER and GUI_NAVIGATION profile";

  ClearCurrentFlightGuiNavigationProvenance();
  constexpr uint64_t inputIdentity = 4201;
  constexpr uint64_t applicationIteration = 77;
  constexpr uint64_t actionIdentity = 4; // ACTION_MOVE_DOWN
  constexpr int64_t windowId = 10000;     // WINDOW_HOME
  const auto existingSelectionMutation = NextFlightDiagnosticIdentity();
  SetCurrentFlightGuiNavigationMutationIdentity(existingSelectionMutation, inputIdentity,
                                                applicationIteration);
  const auto mutationIdentity = RecordFlightGuiNavigationFocusMutation(
      inputIdentity, applicationIteration, 2, actionIdentity, windowId, 9000, 804, true);
  ASSERT_EQ(mutationIdentity, existingSelectionMutation);
  const auto provenance = CurrentFlightGuiNavigationProvenance();
  EXPECT_EQ(provenance.mutationIdentity, mutationIdentity);
  EXPECT_EQ(provenance.inputIdentity, inputIdentity);
  EXPECT_EQ(provenance.applicationIteration, applicationIteration);
  EXPECT_EQ(provenance.navigationEventWatermark, mutationIdentity);
  EXPECT_EQ(provenance.watermarkInputIdentity, inputIdentity);

  EXPECT_EQ(RecordFlightGuiNavigationFocusMutation(inputIdentity, applicationIteration, 2,
                                                   actionIdentity, windowId, 9000, 804, true),
            mutationIdentity)
      << "focus and selection changes from one input must keep one mutation identity";
  EXPECT_EQ(RecordFlightGuiNavigationFocusMutation(inputIdentity, applicationIteration, 2,
                                                   actionIdentity, windowId, 804, 804, true),
            0U)
      << "an action with no focus mutation must not create a navigation identity";
  ClearCurrentFlightGuiNavigationProvenanceIfMatches(mutationIdentity);

  const auto focusOnlyMutation = RecordFlightGuiNavigationFocusMutation(
      inputIdentity + 1, applicationIteration + 1, 3, actionIdentity, windowId, 804, 802, true);
  ASSERT_NE(focusOnlyMutation, 0U);
  const auto focusOnlyProvenance = CurrentFlightGuiNavigationProvenance();
  EXPECT_EQ(focusOnlyProvenance.mutationIdentity, focusOnlyMutation);
  EXPECT_EQ(focusOnlyProvenance.inputIdentity, inputIdentity + 1);
  EXPECT_EQ(focusOnlyProvenance.applicationIteration, applicationIteration + 1);
  ClearCurrentFlightGuiNavigationProvenanceIfMatches(focusOnlyMutation);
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
  EXPECT_TRUE(allows(FlightComponent::DECODER, FlightEvent::ADMIT, 0));
  EXPECT_TRUE(allows(FlightComponent::DECODER, FlightEvent::REJECT, 0));
  EXPECT_FALSE(allows(FlightComponent::DECODER, FlightEvent::STATE, 0));
  EXPECT_FALSE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::STATE,
                      static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_KEY_ACTION)));
  EXPECT_TRUE(FlightRecorderProfileAllows(
      FlightRecorderProfile::GUI_NAVIGATION, FlightComponent::GUI_APPLICATION,
      FlightEvent::STATE,
      static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_KEY_ACTION)));
}

TEST(TestFlightRecorder, OwnerProgressRetainsSparseVideoInvalidRequestBoundaries)
{
  using namespace KODI::UTILS;
  for (uint16_t boundary = static_cast<uint16_t>(FlightVideoInvalidRequestBoundary::PRODUCER_INITIAL_GUARD);
       boundary <= static_cast<uint16_t>(FlightVideoInvalidRequestBoundary::EXECUTOR_WORK_RESERVATION);
       ++boundary)
  {
    EXPECT_TRUE(FlightRecorderProfileAllows(FlightRecorderProfile::OWNER_PROGRESS,
                                            FlightComponent::VIDEO_RENDERER,
                                            FlightEvent::REJECT, boundary));
  }
}

TEST(TestFlightRecorder, VideoQualificationProfilePreservesLineageAndFiltersKnownPolls)
{
  using namespace KODI::UTILS;
  bool valid = false;
  EXPECT_EQ(FlightRecorderProfile::VIDEO_QUALIFICATION,
            ParseFlightRecorderProfile("video_qualification", valid));
  EXPECT_TRUE(valid);
  EXPECT_STREQ("VIDEO_QUALIFICATION",
               FlightRecorderProfileName(FlightRecorderProfile::VIDEO_QUALIFICATION));
  const auto allows = [](FlightComponent c, FlightEvent e, uint16_t r)
  { return FlightRecorderProfileAllows(FlightRecorderProfile::VIDEO_QUALIFICATION, c, e, r); };
  EXPECT_TRUE(allows(FlightComponent::VIDEO_RENDERER, FlightEvent::STATE, 500));
  EXPECT_TRUE(allows(FlightComponent::VIDEO_RENDERER, FlightEvent::STATE, 501));
  EXPECT_TRUE(allows(FlightComponent::VIDEO_RENDERER, FlightEvent::STATE, 502));
  EXPECT_TRUE(allows(FlightComponent::VIDEO_PRODUCER, FlightEvent::SPAN_BEGIN, 28));
  EXPECT_TRUE(allows(FlightComponent::VIDEO_PRODUCER, FlightEvent::SPAN_END, 32));
  EXPECT_TRUE(allows(FlightComponent::LIBPLACEBO_SUBMISSION, FlightEvent::STATE, 1));
  EXPECT_TRUE(allows(FlightComponent::VULKAN_OUTPUT, FlightEvent::SUBMIT, 0));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::COMPLETE, 0));
  EXPECT_TRUE(allows(
      FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE,
      static_cast<uint16_t>(FlightWaylandOutputDiagnosticReason::OUTPUT_SELECTION)));
  EXPECT_TRUE(allows(
      FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE,
      static_cast<uint16_t>(FlightWaylandOutputDiagnosticReason::REALIZED_CONTRACT)));
  EXPECT_TRUE(allows(
      FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE,
      static_cast<uint16_t>(FlightWaylandOutputDiagnosticReason::IMAGE_DESCRIPTION_MARSHALLED)));
  EXPECT_TRUE(allows(
      FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE,
      static_cast<uint16_t>(FlightWaylandOutputDiagnosticReason::IMAGE_DESCRIPTION_PRESENT_BINDING)));
  EXPECT_TRUE(allows(
      FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE,
      static_cast<uint16_t>(
          FlightWaylandOutputDiagnosticReason::IMAGE_DESCRIPTION_PRESENT_BINDING_DETAILS)));
  EXPECT_TRUE(allows(FlightComponent::VIDEO_RENDERER, FlightEvent::STATE, 503));
  EXPECT_FALSE(allows(FlightComponent::VIDEO_RENDERER, FlightEvent::STATE, 504));
  EXPECT_TRUE(allows(FlightComponent::VULKAN_OUTPUT, FlightEvent::REJECT, 999));
  EXPECT_TRUE(allows(FlightComponent::RUNTIME, FlightEvent::REVOKE, 260));
  EXPECT_FALSE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE, 283));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::REJECT, 283));
  EXPECT_FALSE(allows(FlightComponent::RUNTIME, FlightEvent::STATE, 260));
  EXPECT_FALSE(allows(FlightComponent::VIDEO_PRODUCER, FlightEvent::STATE, 41));
  EXPECT_TRUE(allows(FlightComponent::VIDEO_PRODUCER, FlightEvent::STATE, 47));

  // Exact video-to-output handoff observations are retained; adjacent owner polling remains out.
  for (uint16_t reason = 240; reason <= 249; ++reason)
  {
    const bool expected = reason >= 245 && reason <= 248;
    EXPECT_EQ(expected, allows(FlightComponent::VIDEO_DIAGNOSTIC, FlightEvent::STATE, reason))
        << "reason=" << reason;
  }
  EXPECT_FALSE(allows(FlightComponent::VIDEO_DIAGNOSTIC, FlightEvent::SUBMIT, 246));
}

TEST(TestFlightRecorder, AvStartupProfileKeepsAudioAndVideoEdgesButFiltersRepeatedPolls)
{
  using namespace KODI::UTILS;
  bool valid = false;
  EXPECT_EQ(FlightRecorderProfile::AV_STARTUP_QUALIFICATION,
            ParseFlightRecorderProfile("av_startup_qualification", valid));
  EXPECT_TRUE(valid);
  EXPECT_STREQ("AV_STARTUP_QUALIFICATION",
               FlightRecorderProfileName(FlightRecorderProfile::AV_STARTUP_QUALIFICATION));
  const auto allows = [](FlightComponent c, FlightEvent e, uint16_t r)
  {
    return FlightRecorderProfileAllows(FlightRecorderProfile::AV_STARTUP_QUALIFICATION, c, e, r);
  };

  // Exact video lineage, failed admission, native submission and feedback survive.
  EXPECT_TRUE(allows(FlightComponent::VIDEO_RENDERER, FlightEvent::STATE, 500));
  EXPECT_TRUE(allows(FlightComponent::VIDEO_PRODUCER, FlightEvent::SPAN_BEGIN, 28));
  EXPECT_TRUE(allows(FlightComponent::LIBPLACEBO_SUBMISSION, FlightEvent::STATE, 1));
  EXPECT_TRUE(allows(FlightComponent::VULKAN_OUTPUT, FlightEvent::REJECT, 999));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::SUBMIT, 112));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::COMPLETE, 0));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::REJECT, 271));

  // AV evidence includes successful and unsuccessful worker, AE, sink, and clock edges.
  for (uint16_t reason = static_cast<uint16_t>(FlightAvStartupReason::TIMELINE_BOUNDARY);
       reason <= static_cast<uint16_t>(FlightAvStartupReason::AUDIO_SYNC_CORRECTION); ++reason)
    EXPECT_TRUE(allows(FlightComponent::AUDIO_CLOCK, FlightEvent::STATE, reason));
  EXPECT_TRUE(allows(FlightComponent::AUDIO_CLOCK, FlightEvent::SUBMIT, 19));
  EXPECT_TRUE(allows(FlightComponent::AUDIO_CLOCK, FlightEvent::DEFER, 20));
  EXPECT_TRUE(allows(FlightComponent::AUDIO_CLOCK, FlightEvent::REJECT, 22));

  // High-rate readiness events remain eligible for transition deduplication in RecordFlightEvent.
  EXPECT_FALSE(allows(FlightComponent::RENDER_MANAGER, FlightEvent::SPAN_END, 11));
  EXPECT_FALSE(allows(FlightComponent::OUTPUT_SLOT, FlightEvent::SELECT, 208));
  EXPECT_FALSE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE, 297));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::ADMIT, 271));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::COMPLETE, 349));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::DEFER, 349));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::COMPLETE, 348));
  EXPECT_FALSE(allows(FlightComponent::AUDIO_CLOCK, FlightEvent::STATE, 99));
  EXPECT_FALSE(allows(FlightComponent::GUI_APPLICATION, FlightEvent::STATE,
                      static_cast<uint16_t>(FlightGuiPathReason::GUI_NAVIGATION_KEY_ACTION)));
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
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::REJECT, 283));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::DEFER, 348));
  EXPECT_TRUE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE, 349));
  EXPECT_FALSE(allows(FlightComponent::VIDEO_DIAGNOSTIC, FlightEvent::STATE, 242));
  EXPECT_FALSE(allows(FlightComponent::VIDEO_PRODUCER, FlightEvent::STATE, 93));
  EXPECT_FALSE(allows(FlightComponent::WAYLAND_PRESENT, FlightEvent::STATE, 324));

  // Safety failures remain retained even when the corresponding unchanged STATE poll is
  // excluded from this profile.
  EXPECT_TRUE(allows(FlightComponent::RUNTIME, FlightEvent::REJECT, 1));
  EXPECT_TRUE(allows(FlightComponent::VIDEO_DIAGNOSTIC, FlightEvent::REJECT, 242));
  EXPECT_TRUE(allows(FlightComponent::OUTPUT_SLOT, FlightEvent::REVOKE, 0));

  // Rejection events remain retained even when the unchanged reason-283 poll STATE is filtered.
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
  EXPECT_EQ(first.navigationEventWatermark, 7001U);
  EXPECT_EQ(first.watermarkInputIdentity, 8001U);
  EXPECT_EQ(first.watermarkApplicationIteration, 9001U);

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
  const auto materialized = CurrentFlightGuiNavigationProvenance();
  EXPECT_EQ(materialized.mutationIdentity, 0U);
  EXPECT_EQ(materialized.navigationEventWatermark, 7003U);
  EXPECT_EQ(materialized.watermarkInputIdentity, 8003U);
  EXPECT_EQ(materialized.watermarkApplicationIteration, 9003U);
}

TEST(TestFlightRecorder, GuiNavigationSamplingIsBoundedPerStageAndWatermark)
{
  using namespace KODI::UTILS;
  constexpr uint64_t watermark = 0x4755494e4156ULL;
  for (unsigned int sample = 0; sample < 8; ++sample)
    EXPECT_TRUE(ShouldRecordFlightGuiNavigationSample(
        FlightGuiNavigationTraceStage::COMPOSITION, watermark));
  EXPECT_FALSE(ShouldRecordFlightGuiNavigationSample(
      FlightGuiNavigationTraceStage::COMPOSITION, watermark));

  // Independent stages retain their own small budget, and a new exact navigation watermark
  // begins a fresh bounded sample window.
  EXPECT_TRUE(ShouldRecordFlightGuiNavigationSample(
      FlightGuiNavigationTraceStage::COMPOSITION_COMPLETE, watermark));
  EXPECT_TRUE(ShouldRecordFlightGuiNavigationSample(
      FlightGuiNavigationTraceStage::OUTPUT_REJECT, watermark));
  EXPECT_TRUE(ShouldRecordFlightGuiNavigationSample(
      FlightGuiNavigationTraceStage::COMPOSITION, watermark + 1));
  EXPECT_FALSE(ShouldRecordFlightGuiNavigationSample(FlightGuiNavigationTraceStage::COUNT,
                                                     watermark));
  EXPECT_FALSE(ShouldRecordFlightGuiNavigationSample(
      FlightGuiNavigationTraceStage::COMPOSITION, 0));
}

TEST(TestFlightRecorder, GuiNavigationSnapshotSelectionUsesFullImmutableIdentity)
{
  using namespace KODI::UTILS;
  FlightGuiNavigationSnapshotTracker tracker;
  FlightGuiNavigationSnapshotIdentity first{101, 202, 303, 404, 5, 2, 7, 8, 9, 10};
  FlightGuiNavigationSnapshotIdentity previous{};
  EXPECT_EQ(FlightGuiNavigationSnapshotSelection::SELECTED, tracker.Select(first));
  EXPECT_TRUE(tracker.IsSelected(first));
  EXPECT_EQ(FlightGuiNavigationSnapshotSelection::ALREADY_SELECTED, tracker.Select(first));

  auto reusedSlot = first;
  reusedSlot.targetSlotGeneration++;
  EXPECT_FALSE(tracker.IsSelected(reusedSlot));
  EXPECT_EQ(FlightGuiNavigationSnapshotSelection::ADVANCED,
            tracker.Select(reusedSlot, &previous));
  EXPECT_EQ(first, previous);
  EXPECT_TRUE(tracker.IsSelected(first));
  EXPECT_FALSE(tracker.IsSelected(reusedSlot));

  auto nextMutation = first;
  ++nextMutation.navigationEventWatermark;
  nextMutation.contentGeneration++;
  EXPECT_EQ(FlightGuiNavigationSnapshotSelection::SELECTED, tracker.Select(nextMutation));
  EXPECT_EQ(2U, tracker.SelectedCount());
}

TEST(TestFlightRecorder, OutputSourceCorrelationJoinsLeaseIdentityAcrossCommandNamespaces)
{
  using namespace KODI::UTILS;
  const FlightGuiTargetResourceIdentity compositionDestination{11, 2, 17, 23, 29, 31};
  const FlightGuiTargetResourceIdentity outputSource = compositionDestination;
  const FlightGuiTargetResourceIdentity outputTarget{37, 3, 41, 43, 47, 31};
  constexpr uint64_t compositionCommand = 1001;
  constexpr uint64_t outputCommand = 2002;
  const FlightGuiNavigationSnapshotIdentity snapshot{53, 54, 55, 56, 57, 1, 58, 59, 60, 31};
  const auto compositionFacts = MakeFlightGuiCompositionTargetCorrelationFacts(
      53, compositionCommand, 61, compositionDestination, snapshot);
  const auto compositionSnapshotFacts = MakeFlightGuiCompositionSnapshotCorrelationFacts(
      compositionCommand, 61, snapshot);
  const auto facts = MakeFlightGuiOutputSourceCorrelationFacts(
      53, outputCommand, outputSource, outputTarget);

  EXPECT_NE(compositionCommand, outputCommand)
      << "composition and output command identities are independent namespaces";
  EXPECT_EQ(compositionCommand, compositionFacts[1]);
  EXPECT_EQ(compositionDestination.poolGeneration, compositionFacts[3]);
  EXPECT_EQ(compositionDestination.slot, compositionFacts[4]);
  EXPECT_EQ(compositionDestination.slotGeneration, compositionFacts[5]);
  EXPECT_EQ(compositionDestination.targetGeneration, compositionFacts[6]);
  EXPECT_EQ(compositionDestination.imageGeneration, compositionFacts[7]);
  EXPECT_EQ(compositionDestination.executionContextGeneration, compositionFacts[8]);
  EXPECT_EQ(snapshot.navigationEventWatermark, compositionSnapshotFacts[0]);
  EXPECT_EQ(compositionCommand, compositionSnapshotFacts[1]);
  EXPECT_EQ(61U, compositionSnapshotFacts[2]);
  EXPECT_EQ(snapshot.watermarkInputIdentity, compositionSnapshotFacts[3]);
  EXPECT_EQ(snapshot.watermarkApplicationIteration, compositionSnapshotFacts[4]);
  EXPECT_EQ(snapshot.contentGeneration, compositionSnapshotFacts[5]);
  EXPECT_EQ(snapshot.targetPoolGeneration, compositionSnapshotFacts[6]);
  EXPECT_EQ(snapshot.targetSlot, compositionSnapshotFacts[7]);
  EXPECT_EQ(snapshot.targetSlotGeneration, compositionSnapshotFacts[8]);
  EXPECT_EQ(snapshot.targetGeneration, compositionSnapshotFacts[9]);
  EXPECT_EQ(snapshot.imageGeneration, compositionSnapshotFacts[10]);
  EXPECT_EQ(snapshot.executionContextGeneration, compositionSnapshotFacts[11]);
  EXPECT_EQ(53U, facts[0]);
  EXPECT_EQ(outputCommand, facts[1]);
  EXPECT_EQ(compositionDestination.poolGeneration, facts[2]);
  EXPECT_EQ(compositionDestination.slot, facts[3]);
  EXPECT_EQ(compositionDestination.slotGeneration, facts[4]);
  EXPECT_EQ(compositionDestination.targetGeneration, facts[5]);
  EXPECT_EQ(compositionDestination.imageGeneration, facts[6]);
  EXPECT_EQ(compositionDestination.executionContextGeneration, facts[7]);
  EXPECT_EQ(outputTarget.poolGeneration, facts[8]);
  EXPECT_EQ(outputTarget.slot, facts[9]);
  EXPECT_EQ(outputTarget.slotGeneration, facts[10]);
  EXPECT_EQ(outputTarget.targetGeneration, facts[11]);

  auto reusedSource = outputSource;
  ++reusedSource.slotGeneration;
  const auto reusedFacts = MakeFlightGuiOutputSourceCorrelationFacts(
      53, outputCommand, reusedSource, outputTarget);
  EXPECT_NE(facts, reusedFacts) << "slot reuse must not alias a previous source generation";
  const auto outputTargetFacts = MakeFlightGuiOutputTargetCorrelationFacts(
      53, outputCommand, 65, outputTarget);
  EXPECT_EQ(outputTarget.poolGeneration, outputTargetFacts[3]);
  EXPECT_EQ(outputTarget.slot, outputTargetFacts[4]);
  EXPECT_EQ(outputTarget.slotGeneration, outputTargetFacts[5]);
  EXPECT_EQ(outputTarget.targetGeneration, outputTargetFacts[6]);
  EXPECT_EQ(outputTarget.imageGeneration, outputTargetFacts[7]);
  EXPECT_EQ(outputTarget.executionContextGeneration, outputTargetFacts[8]);
  auto reusedOutput = outputTarget;
  ++reusedOutput.imageGeneration;
  EXPECT_NE(outputTargetFacts,
            MakeFlightGuiOutputTargetCorrelationFacts(53, outputCommand, 65, reusedOutput));
}

TEST(TestFlightRecorder, GuiNavigationSnapshotAdvanceIsDistinctFromFeedbackPresentation)
{
  using namespace KODI::UTILS;
  FlightGuiNavigationSnapshotTracker tracker;
  const FlightGuiNavigationSnapshotIdentity selected{701, 702, 703, 704, 7, 1, 8, 9, 10, 11};
  ASSERT_EQ(FlightGuiNavigationSnapshotSelection::SELECTED, tracker.Select(selected));
  auto laterSnapshot = selected;
  ++laterSnapshot.contentGeneration;
  ++laterSnapshot.targetSlotGeneration;
  FlightGuiNavigationSnapshotIdentity prior{};
  EXPECT_EQ(FlightGuiNavigationSnapshotSelection::ADVANCED,
            tracker.Select(laterSnapshot, &prior));
  EXPECT_EQ(selected, prior)
      << "a later content generation is a separate event and cannot impersonate presentation";
  EXPECT_TRUE(tracker.IsSelected(selected));
  EXPECT_FALSE(tracker.IsSelected(laterSnapshot));

  constexpr uint64_t feedbackId = 8002;
  const auto wsi = MakeFlightGuiWsiCorrelationFacts(feedbackId, selected, 44);
  const FlightGuiTargetResourceIdentity output{90, 4, 91, 92, 93, 94};
  const auto wsiOutput = MakeFlightGuiWsiOutputCorrelationFacts(
      feedbackId, 44, output, 95, 96, 7, 97);
  const uint64_t callbackFeedbackId = feedbackId; // WinSystem callback's submission record key
  EXPECT_EQ(callbackFeedbackId, wsi[0]);
  EXPECT_EQ(selected.navigationEventWatermark, wsi[1]);
  EXPECT_EQ(selected.contentGeneration, wsi[4]);
  EXPECT_EQ(selected.targetSlotGeneration, wsi[7]);
  EXPECT_EQ(selected.executionContextGeneration, wsi[10]);
  EXPECT_EQ(44U, wsi[11]);
  EXPECT_EQ(feedbackId, wsiOutput[0]);
  EXPECT_EQ(44U, wsiOutput[1]);
  EXPECT_EQ(output.poolGeneration, wsiOutput[2]);
  EXPECT_EQ(output.slot, wsiOutput[3]);
  EXPECT_EQ(output.slotGeneration, wsiOutput[4]);
  EXPECT_EQ(output.targetGeneration, wsiOutput[5]);
  EXPECT_EQ(output.imageGeneration, wsiOutput[6]);
  EXPECT_EQ(output.executionContextGeneration, wsiOutput[7]);
  EXPECT_EQ(95U, wsiOutput[8]);
  EXPECT_EQ(96U, wsiOutput[9]);
  EXPECT_EQ(7U, wsiOutput[10]);
  EXPECT_EQ(97U, wsiOutput[11]);
}

TEST(TestFlightRecorder, GuiNavigationSnapshotAndFeedbackStateRemainBounded)
{
  using namespace KODI::UTILS;
  FlightGuiNavigationSnapshotTracker tracker;
  for (std::size_t i = 0; i < FlightGuiNavigationSnapshotTracker::MAX_SNAPSHOTS; ++i)
  {
    const FlightGuiNavigationSnapshotIdentity identity{i + 1, i + 2, i + 3, i + 4,
                                                        i + 5, i % 4, i + 6, i + 7,
                                                        i + 8, i + 9};
    EXPECT_EQ(FlightGuiNavigationSnapshotSelection::SELECTED, tracker.Select(identity));
  }
  EXPECT_EQ(FlightGuiNavigationSnapshotTracker::MAX_SNAPSHOTS, tracker.SelectedCount());
  const FlightGuiNavigationSnapshotIdentity overflow{9999, 2, 3, 4, 5, 1, 6, 7, 8, 9};
  EXPECT_EQ(FlightGuiNavigationSnapshotSelection::CAPACITY_EXHAUSTED,
            tracker.Select(overflow));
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

TEST(TestFlightRecorder, OwnerTransferDeduplicatorKeepsIndependentAbaState)
{
  using Deduplicator = KODI::UTILS::FlightRecorderOwnerTransitionDeduplicator;
  Deduplicator deduplicator;
  Deduplicator::Key ownerA{};
  ownerA[0] = 10; // Exact current source/target state; opportunity ID is absent.
  Deduplicator::Key ownerB{};
  ownerB[0] = 20;

  EXPECT_TRUE(deduplicator.ShouldRecord(3, ownerA));
  EXPECT_TRUE(deduplicator.ShouldRecord(4, ownerB));
  EXPECT_FALSE(deduplicator.ShouldRecord(3, ownerA)); // A/B/A is unchanged for owner 3.
  EXPECT_FALSE(deduplicator.ShouldRecord(4, ownerB));

  auto nextSourceA = ownerA;
  ++nextSourceA[0];
  EXPECT_TRUE(deduplicator.ShouldRecord(3, nextSourceA));
  EXPECT_FALSE(deduplicator.ShouldRecord(4, ownerB));

  // The fixed-capacity cache evicts an old owner by LRU. Re-observation after eviction may
  // produce an extra record, but a changed identity is never hidden by another owner's traffic.
  for (uint64_t owner = 10; owner < 10 + Deduplicator::OWNER_COUNT; ++owner)
  {
    Deduplicator::Key key{};
    key[0] = owner;
    EXPECT_TRUE(deduplicator.ShouldRecord(owner, key));
  }
  EXPECT_TRUE(deduplicator.ShouldRecord(3, ownerA));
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
  const std::string path = FlightRecorderTestPath("profile");
  std::remove(path.c_str());
  std::remove((path + ".flightbin").c_str());
  const pid_t child = fork();
  ASSERT_GE(child, 0);
  if (child == 0)
  {
    setenv("KODI_VULKAN_FLIGHT_RECORDER", path.c_str(), 1);
    setenv("KODI_VULKAN_FLIGHT_RECORDER_EVENTS", "8", 1);
    setenv("KODI_VULKAN_FLIGHT_PROFILE", "CLOCK_CADENCE", 1);
    execl("/proc/self/exe", "kodi-test", "--flight-recorder-focused-profile-test-child",
          static_cast<char*>(nullptr));
    _exit(127);
  }

  int status{};
  ASSERT_EQ(waitpid(child, &status, 0), child);
  ASSERT_TRUE(WIFEXITED(status));
  ASSERT_EQ(WEXITSTATUS(status), 0);
  std::ifstream input(path + ".flightbin", std::ios::binary);
  ASSERT_TRUE(input.good());
  std::array<char, 80 + 8 * 136> bytes{};
  input.read(bytes.data(), bytes.size());
  ASSERT_EQ(static_cast<std::streamsize>(bytes.size()), input.gcount());
  uint32_t version{}, profile{};
  uint64_t capacity{}, attempted{}, selected{}, filtered{};
  std::memcpy(&version, bytes.data() + 8, sizeof(version));
  std::memcpy(&capacity, bytes.data() + 16, sizeof(capacity));
  std::memcpy(&selected, bytes.data() + 32, sizeof(selected));
  std::memcpy(&filtered, bytes.data() + 56, sizeof(filtered));
  attempted = selected + filtered;
  std::memcpy(&profile, bytes.data() + 72, sizeof(profile));
  EXPECT_EQ(4u, version);
  EXPECT_EQ(8u, capacity);
  EXPECT_EQ(4u, attempted);
  EXPECT_EQ(3u, selected);
  EXPECT_EQ(1u, filtered);
  EXPECT_EQ(static_cast<uint32_t>(KODI::UTILS::FlightRecorderProfile::CLOCK_CADENCE), profile);
  std::vector<uint16_t> components;
  for (std::size_t slot = 0; slot < 8; ++slot)
  {
    const std::size_t offset = 80 + slot * 136;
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

TEST(TestFlightRecorder, GuiNavigationProfileSerializesCorrelationThroughPresentedAndDiscarded)
{
  const std::string path = FlightRecorderTestPath("gui-navigation");
  std::remove(path.c_str());
  std::remove((path + ".flightbin").c_str());
  const pid_t child = fork();
  ASSERT_GE(child, 0);
  if (child == 0)
  {
    setenv("KODI_VULKAN_FLIGHT_RECORDER", path.c_str(), 1);
    setenv("KODI_VULKAN_FLIGHT_RECORDER_EVENTS", "16", 1);
    setenv("KODI_VULKAN_FLIGHT_PROFILE", "GUI_NAVIGATION", 1);
    execl("/proc/self/exe", "kodi-test", "--flight-recorder-gui-navigation-test-child",
          static_cast<char*>(nullptr));
    _exit(127);
  }

  int status{};
  ASSERT_EQ(waitpid(child, &status, 0), child);
  ASSERT_TRUE(WIFEXITED(status));
  ASSERT_EQ(WEXITSTATUS(status), 0);
  std::ifstream input(path + ".flightbin", std::ios::binary);
  ASSERT_TRUE(input.good());
  std::vector<char> bytes(80 + 16 * 136);
  input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  ASSERT_EQ(static_cast<std::streamsize>(bytes.size()), input.gcount());
  uint32_t profile{};
  uint64_t attempted{}, selected{};
  std::memcpy(&attempted, bytes.data() + 32, sizeof(attempted));
  std::memcpy(&selected, bytes.data() + 32, sizeof(selected));
  std::memcpy(&profile, bytes.data() + 72, sizeof(profile));
  EXPECT_EQ(14U, attempted);
  EXPECT_EQ(14U, selected);
  EXPECT_EQ(static_cast<uint32_t>(KODI::UTILS::FlightRecorderProfile::GUI_NAVIGATION), profile);

  constexpr std::array<uint16_t, 14> components{21, 21, 21, 13, 13, 13, 5,
                                                5,  6,  6,  6,  6,  6,  6};
  constexpr std::array<uint16_t, 14> events{12, 12, 12, 12, 3, 4, 3,
                                            4,  3,  3,  12, 12, 4, 5};
  constexpr std::array<uint16_t, 14> reasons{23, 42, 43, 44, 45, 46, 47,
                                             48, 49, 49, 62, 63, 0,  0};
  constexpr std::array<uint64_t, 14> correlationA{202, 202, 101, 101, 101, 101, 101,
                                                 101, 101, 101, 606, 606, 606, 607};
  constexpr std::array<uint64_t, 14> correlationB{1, 1, 202, 202, 202, 202, 202,
                                                 202, 202, 202, 101, 1, 1, 1};
  for (std::size_t i = 0; i < components.size(); ++i)
  {
    const std::size_t offset = 80 + i * 136;
    uint16_t component{}, event{}, reason{};
    std::memcpy(&component, bytes.data() + offset + 24, sizeof(component));
    std::memcpy(&event, bytes.data() + offset + 26, sizeof(event));
    std::memcpy(&reason, bytes.data() + offset + 30, sizeof(reason));
    EXPECT_EQ(components[i], component);
    EXPECT_EQ(events[i], event);
    EXPECT_EQ(reasons[i], reason);
    uint64_t watermark{}, feedbackOrFrameIdentity{};
    std::memcpy(&watermark, bytes.data() + offset + 32, sizeof(watermark));
    std::memcpy(&feedbackOrFrameIdentity, bytes.data() + offset + 40,
                sizeof(feedbackOrFrameIdentity));
    EXPECT_EQ(correlationA[i], watermark);
    EXPECT_EQ(correlationB[i], feedbackOrFrameIdentity);
  }
  const std::size_t wsiSnapshotOffset = 80 + 10 * 136;
  const std::size_t wsiOutputOffset = 80 + 11 * 136;
  const std::size_t presentedOffset = 80 + 12 * 136;
  uint64_t wsiFeedback{}, wsiSurfaceGeneration{}, presentedFeedback{}, presentedSurfaceGeneration{};
  std::memcpy(&wsiFeedback, bytes.data() + wsiSnapshotOffset + 32, sizeof(wsiFeedback));
  std::memcpy(&wsiSurfaceGeneration, bytes.data() + wsiSnapshotOffset + 32 + 11 * 8,
              sizeof(wsiSurfaceGeneration));
  std::memcpy(&presentedFeedback, bytes.data() + presentedOffset + 32,
              sizeof(presentedFeedback));
  std::memcpy(&presentedSurfaceGeneration, bytes.data() + presentedOffset + 32 + 10 * 8,
              sizeof(presentedSurfaceGeneration));
  EXPECT_EQ(606U, wsiFeedback);
  EXPECT_EQ(wsiFeedback, presentedFeedback);
  EXPECT_EQ(1U, wsiSurfaceGeneration);
  EXPECT_EQ(wsiSurfaceGeneration, presentedSurfaceGeneration);
  uint64_t outputFeedback{}, outputSurfaceGeneration{}, outputPool{}, outputSlotGeneration{};
  std::memcpy(&outputFeedback, bytes.data() + wsiOutputOffset + 32, sizeof(outputFeedback));
  std::memcpy(&outputSurfaceGeneration, bytes.data() + wsiOutputOffset + 40,
              sizeof(outputSurfaceGeneration));
  std::memcpy(&outputPool, bytes.data() + wsiOutputOffset + 48, sizeof(outputPool));
  std::memcpy(&outputSlotGeneration, bytes.data() + wsiOutputOffset + 64,
              sizeof(outputSlotGeneration));
  EXPECT_EQ(presentedFeedback, outputFeedback);
  EXPECT_EQ(presentedSurfaceGeneration, outputSurfaceGeneration);
  EXPECT_EQ(70U, outputPool);
  EXPECT_EQ(71U, outputSlotGeneration);
  uint64_t snapshotWatermark{}, snapshotContent{}, snapshotSlotGeneration{};
  std::memcpy(&snapshotWatermark, bytes.data() + wsiSnapshotOffset + 32 + 8,
              sizeof(snapshotWatermark));
  std::memcpy(&snapshotContent, bytes.data() + wsiSnapshotOffset + 32 + 4 * 8,
              sizeof(snapshotContent));
  std::memcpy(&snapshotSlotGeneration, bytes.data() + wsiSnapshotOffset + 32 + 7 * 8,
              sizeof(snapshotSlotGeneration));
  EXPECT_EQ(101U, snapshotWatermark);
  EXPECT_EQ(55U, snapshotContent);
  EXPECT_EQ(2U, snapshotSlotGeneration);
  std::remove(path.c_str());
  std::remove((path + ".flightbin").c_str());
}

TEST(TestFlightRecorder, ExplicitSidecarPathIsUsedAndCanBeRecovered)
{
  const std::string basePath = FlightRecorderTestPath("recorder-sidecar");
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
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_PROFILE", "FULL", 1));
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
  std::array<char, 80 + 4 * 136> bytes{};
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

TEST(TestFlightRecorder, VideoQualificationFiltersPollingAndPersistsDistinctLossCounters)
{
  using namespace KODI::UTILS;
  const std::string basePath = FlightRecorderTestPath("recorder-video-qualification");
  const std::string sidecarPath = basePath + ".flightbin";
  std::remove(basePath.c_str());
  std::remove(sidecarPath.c_str());
  const pid_t child = fork();
  ASSERT_GE(child, 0);
  if (child == 0)
  {
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_RECORDER", basePath.c_str(), 1));
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_RECORDER_SIDECAR", sidecarPath.c_str(), 1));
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_RECORDER_REQUIRE_SIDECAR", "1", 1));
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_RECORDER_EVENTS", "20", 1));
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_PROFILE", "VIDEO_QUALIFICATION", 1));
    execl("/proc/self/exe", "kodi-test", "--flight-recorder-video-qualification-child",
          static_cast<char*>(nullptr));
    _exit(127);
  }
  int childStatus{};
  ASSERT_EQ(child, waitpid(child, &childStatus, 0));
  ASSERT_TRUE(WIFEXITED(childStatus));
  ASSERT_EQ(0, WEXITSTATUS(childStatus));

  std::ifstream input(sidecarPath, std::ios::binary);
  ASSERT_TRUE(input.good());
  std::array<char, 80 + 20 * 136> bytes{};
  input.read(bytes.data(), bytes.size());
  ASSERT_EQ(static_cast<std::streamsize>(bytes.size()), input.gcount());
  uint32_t version{}, profile{}, profileValid{};
  uint64_t capacity{}, selected{}, overwritten{}, failures{}, filtered{}, highestOccupancy{};
  std::memcpy(&version, bytes.data() + 8, sizeof(version));
  std::memcpy(&capacity, bytes.data() + 16, sizeof(capacity));
  std::memcpy(&selected, bytes.data() + 32, sizeof(selected));
  std::memcpy(&overwritten, bytes.data() + 40, sizeof(overwritten));
  std::memcpy(&failures, bytes.data() + 48, sizeof(failures));
  std::memcpy(&filtered, bytes.data() + 56, sizeof(filtered));
  std::memcpy(&highestOccupancy, bytes.data() + 64, sizeof(highestOccupancy));
  std::memcpy(&profile, bytes.data() + 72, sizeof(profile));
  std::memcpy(&profileValid, bytes.data() + 76, sizeof(profileValid));
  EXPECT_EQ(4u, version);
  EXPECT_EQ(20u, capacity);
  EXPECT_EQ(17u, selected);
  EXPECT_EQ(17u, highestOccupancy);
  EXPECT_EQ(0u, overwritten);
  EXPECT_EQ(0u, failures);
  EXPECT_EQ(1006u, filtered);
  EXPECT_EQ(static_cast<uint32_t>(FlightRecorderProfile::VIDEO_QUALIFICATION), profile);
  EXPECT_EQ(1u, profileValid);

  bool hasOperation{}, hasEnvelope{}, hasContributor{}, hasProducerBegin{}, hasProducerEnd{},
      hasFailure{};
  std::array<uint32_t, 4> handoffReasonCounts{};
  for (std::size_t slot = 0; slot < 20; ++slot)
  {
    const std::size_t offset = 80 + slot * 136;
    uint16_t component{}, event{}, reason{};
    uint64_t sequence{}, stamp{};
    std::memcpy(&sequence, bytes.data() + offset, sizeof(sequence));
    std::memcpy(&component, bytes.data() + offset + 24, sizeof(component));
    std::memcpy(&event, bytes.data() + offset + 26, sizeof(event));
    std::memcpy(&reason, bytes.data() + offset + 30, sizeof(reason));
    std::memcpy(&stamp, bytes.data() + offset + 128, sizeof(stamp));
    if (stamp != sequence * 2 + 2)
      continue;
    hasOperation |= component == static_cast<uint16_t>(FlightComponent::VIDEO_RENDERER) &&
                    reason == static_cast<uint16_t>(FlightVideoQualificationReason::AUTHORIZED_OPERATION);
    hasEnvelope |= component == static_cast<uint16_t>(FlightComponent::VIDEO_RENDERER) &&
                   reason == static_cast<uint16_t>(FlightVideoQualificationReason::SIGNAL_ENVELOPE);
    hasContributor |= component == static_cast<uint16_t>(FlightComponent::VIDEO_RENDERER) &&
                      reason == static_cast<uint16_t>(FlightVideoQualificationReason::CONTRIBUTOR) &&
                      event == static_cast<uint16_t>(FlightEvent::STATE);
    hasProducerBegin |= component == static_cast<uint16_t>(FlightComponent::VIDEO_PRODUCER) &&
                        event == static_cast<uint16_t>(FlightEvent::SPAN_BEGIN) && reason == 28;
    hasProducerEnd |= component == static_cast<uint16_t>(FlightComponent::VIDEO_PRODUCER) &&
                      event == static_cast<uint16_t>(FlightEvent::SPAN_END) && reason == 28;
    hasFailure |= component == static_cast<uint16_t>(FlightComponent::VIDEO_RENDERER) &&
                  event == static_cast<uint16_t>(FlightEvent::REJECT) && reason == 3;
    if (component == static_cast<uint16_t>(FlightComponent::VIDEO_DIAGNOSTIC) &&
        event == static_cast<uint16_t>(FlightEvent::STATE) && reason >= 245 && reason <= 248)
      ++handoffReasonCounts[reason - 245];
  }
  EXPECT_TRUE(hasOperation);
  EXPECT_TRUE(hasEnvelope);
  EXPECT_TRUE(hasContributor);
  EXPECT_TRUE(hasProducerBegin);
  EXPECT_TRUE(hasProducerEnd);
  EXPECT_TRUE(hasFailure);
  EXPECT_EQ((std::array<uint32_t, 4>{2, 3, 3, 2}), handoffReasonCounts);
  std::ifstream jsonl(basePath);
  std::string header;
  ASSERT_TRUE(std::getline(jsonl, header));
  EXPECT_NE(std::string::npos, header.find("\"filtered\":1006"));
  EXPECT_NE(std::string::npos, header.find("\"attempted\":1023"));
  EXPECT_NE(std::string::npos, header.find("\"selected\":17"));
  std::remove(basePath.c_str());
  std::remove(sidecarPath.c_str());
}

TEST(TestFlightRecorder, QualificationTransitionFilterReducesPollingWithoutLosingLineage)
{
  using namespace KODI::UTILS;
  const std::string basePath = FlightRecorderTestPath("recorder-transition-volume");
  const std::string sidecarPath = basePath + ".flightbin";
  std::remove(basePath.c_str());
  std::remove(sidecarPath.c_str());
  const pid_t child = fork();
  ASSERT_GE(child, 0);
  if (child == 0)
  {
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_RECORDER", basePath.c_str(), 1));
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_RECORDER_SIDECAR", sidecarPath.c_str(), 1));
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_RECORDER_REQUIRE_SIDECAR", "1", 1));
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_RECORDER_EVENTS", "4096", 1));
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_PROFILE", "AV_STARTUP_QUALIFICATION", 1));
    execl("/proc/self/exe", "kodi-test", "--flight-recorder-transition-volume-child",
          static_cast<char*>(nullptr));
    _exit(127);
  }
  int childStatus{};
  ASSERT_EQ(child, waitpid(child, &childStatus, 0));
  ASSERT_TRUE(WIFEXITED(childStatus));
  ASSERT_EQ(0, WEXITSTATUS(childStatus));

  std::ifstream trace(basePath);
  ASSERT_TRUE(trace.good());
  std::string header;
  ASSERT_TRUE(std::getline(trace, header));
  const auto field = [&header](std::string_view name) -> uint64_t
  {
    const std::string key = "\"" + std::string(name) + "\":";
    const auto start = header.find(key);
    if (start == std::string::npos)
      return UINT64_MAX;
    const auto valueStart = start + key.size();
    return std::strtoull(header.c_str() + valueStart, nullptr, 10);
  };
  const uint64_t attempted = field("attempted");
  const uint64_t selected = field("selected");
  const uint64_t filtered = field("filtered");
  EXPECT_GT(attempted, 50000u);
  EXPECT_LT(selected, 512u);
  EXPECT_EQ(attempted, selected + filtered);
  EXPECT_EQ(0u, field("overwritten"));
  EXPECT_EQ(0u, field("dropped"));

  std::size_t videoSubmissions{};
  std::size_t distinctFailureTransitions{};
  std::size_t barrierEvents{};
  std::string line;
  while (std::getline(trace, line))
  {
    videoSubmissions += line.find("\"component\":18,\"event\":3,\"result\":1,\"reason\":7") !=
                        std::string::npos;
    distinctFailureTransitions += line.find("\"component\":6,\"event\":5,\"result\":") !=
                                  std::string::npos &&
                                  line.find("\"reason\":283") != std::string::npos;
    barrierEvents += line.find("\"component\":8") != std::string::npos &&
                     line.find("\"reason\":610") != std::string::npos;
  }
  EXPECT_EQ(200u, videoSubmissions);
  EXPECT_EQ(3u, distinctFailureTransitions);
  EXPECT_EQ(1u, barrierEvents);
  std::fprintf(stderr,
               "FLIGHT_RECORDER_SYNTHETIC_PROFILE attempted=%llu selected=%llu filtered=%llu "
               "ratio=%.4f video_submissions=%zu failure_transitions=%zu barrier=%zu\n",
               static_cast<unsigned long long>(attempted),
               static_cast<unsigned long long>(selected),
               static_cast<unsigned long long>(filtered),
               attempted ? static_cast<double>(selected) / static_cast<double>(attempted) : 0.0,
               videoSubmissions, distinctFailureTransitions, barrierEvents);
  std::remove(basePath.c_str());
  std::remove(sidecarPath.c_str());
}

TEST(TestFlightRecorder, RequiredSidecarFailureDoesNotSilentlyUseHeapFallback)
{
  const std::string basePath = FlightRecorderTestPath("recorder-required-sidecar");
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
  const std::string basePath = FlightRecorderTestPath("recorder-crash");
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
    static_cast<void>(setenv("KODI_VULKAN_FLIGHT_PROFILE", "FULL", 1));
    execl("/proc/self/exe", "kodi-test", "--flight-recorder-crash-test-child",
          static_cast<char*>(nullptr));
    _exit(127);
  }

  int childStatus{};
  ASSERT_EQ(child, waitpid(child, &childStatus, 0));
  ASSERT_TRUE(WIFSIGNALED(childStatus));
  EXPECT_EQ(SIGABRT, WTERMSIG(childStatus));

  std::ifstream input(binaryPath, std::ios::binary);
  ASSERT_TRUE(input.good());
  std::array<char, 80 + 4 * 136> bytes{};
  input.read(bytes.data(), bytes.size());
  ASSERT_EQ(static_cast<std::streamsize>(bytes.size()), input.gcount());
  EXPECT_EQ(std::string_view("KODIFLT1", 8), std::string_view(bytes.data(), 8));
  constexpr std::size_t firstRecordOffset = 80;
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
  uint64_t selected{}, overwritten{}, writeFailures{}, filtered{}, highestOccupancy{};
  std::memcpy(&selected, bytes.data() + 32, sizeof(selected));
  std::memcpy(&overwritten, bytes.data() + 40, sizeof(overwritten));
  std::memcpy(&writeFailures, bytes.data() + 48, sizeof(writeFailures));
  std::memcpy(&filtered, bytes.data() + 56, sizeof(filtered));
  std::memcpy(&highestOccupancy, bytes.data() + 64, sizeof(highestOccupancy));
  EXPECT_EQ(8u, selected);
  EXPECT_EQ(4u, overwritten);
  EXPECT_EQ(0u, writeFailures);
  EXPECT_EQ(0u, filtered);
  EXPECT_EQ(4u, highestOccupancy);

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
  EXPECT_EQ(4u, selected - recovered.size());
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

TEST(TestFlightRecorder, IndependentOwnerReleaseTraceHasBoundedProfileAdmission)
{
  using namespace KODI::UTILS;
  const auto reason = static_cast<uint16_t>(FlightGenericSdrPresentReason::OWNER_PRESENTATION_RELEASE);
  for (const auto profile : {FlightRecorderProfile::OWNER_PROGRESS,
                             FlightRecorderProfile::VULKAN_PRESENTATION,
                             FlightRecorderProfile::SLOT_ADMISSION,
                             FlightRecorderProfile::VIDEO_QUALIFICATION})
  {
    EXPECT_TRUE(FlightRecorderProfileAllows(profile, FlightComponent::WAYLAND_PRESENT,
                                           FlightEvent::ADMIT, reason));
    EXPECT_TRUE(FlightRecorderProfileAllows(profile, FlightComponent::WAYLAND_PRESENT,
                                           FlightEvent::COMPLETE, reason));
    EXPECT_FALSE(FlightRecorderProfileAllows(profile, FlightComponent::WAYLAND_PRESENT,
                                            FlightEvent::STATE, reason));
  }
  EXPECT_FALSE(FlightRecorderProfileAllows(FlightRecorderProfile::GUI_NAVIGATION,
                                          FlightComponent::WAYLAND_PRESENT,
                                          FlightEvent::ADMIT, reason));
}

TEST(TestFlightRecorder, PythonLifecyclePreservesFocusedProfileBoundaries)
{
  using namespace KODI::UTILS;
  EXPECT_TRUE(FlightRecorderProfileAllows(FlightRecorderProfile::FULL,
                                          FlightComponent::PYTHON_LIFECYCLE, FlightEvent::STATE, 20));
  EXPECT_TRUE(FlightRecorderProfileAllows(FlightRecorderProfile::SHUTDOWN_OWNERSHIP,
                                          FlightComponent::PYTHON_LIFECYCLE, FlightEvent::STATE, 20));
  EXPECT_FALSE(FlightRecorderProfileAllows(FlightRecorderProfile::GUI_NAVIGATION,
                                           FlightComponent::PYTHON_LIFECYCLE, FlightEvent::STATE, 20));
}

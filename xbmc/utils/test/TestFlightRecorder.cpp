#include "utils/FlightRecorder.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>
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
      KODI::UTILS::RecordFlightEvent(KODI::UTILS::FlightComponent::RUNTIME,
                                     KODI::UTILS::FlightEvent::STATE, 1, 0,
                                     {sequence, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12});
    std::raise(SIGABRT);
    _exit(99);
  }

  int childStatus{};
  ASSERT_EQ(child, waitpid(child, &childStatus, 0));
  ASSERT_TRUE(WIFSIGNALED(childStatus));
  EXPECT_EQ(SIGABRT, WTERMSIG(childStatus));

  std::ifstream input(binaryPath, std::ios::binary);
  ASSERT_TRUE(input.good());
  std::array<char, 40 + 4 * 136> bytes{};
  input.read(bytes.data(), bytes.size());
  ASSERT_EQ(static_cast<std::streamsize>(bytes.size()), input.gcount());
  EXPECT_EQ(std::string_view("KODIFLT1", 8), std::string_view(bytes.data(), 8));
  uint64_t attempted{};
  std::memcpy(&attempted, bytes.data() + 32, sizeof(attempted));
  EXPECT_EQ(8u, attempted);

  std::vector<uint64_t> recovered;
  for (std::size_t slot = 0; slot < 4; ++slot)
  {
    const std::size_t offset = 40 + slot * 136;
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

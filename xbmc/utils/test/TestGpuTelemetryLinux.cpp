/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "utils/GpuTelemetryLinux.h"
#include "utils/GpuTelemetryNvmlAbi.h"
#include "utils/GpuTelemetryStore.h"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>

#include <gtest/gtest.h>
#if defined(KODI_TEST_HAVE_NVML_HEADER)
#include <nvml.h>
#endif
#include <dlfcn.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

namespace
{
using namespace KODI::UTILS;
using KODI::RENDERING::GraphicsBackendType;
using KODI::RENDERING::GraphicsExecutionContextIdentity;
using KODI::RENDERING::GraphicsPhysicalDeviceIdentity;

#if defined(KODI_TEST_HAVE_NVML_HEADER)
static_assert(sizeof(NVML_ABI::Utilization) == sizeof(nvmlUtilization_t));
static_assert(sizeof(NVML_ABI::Memory) == sizeof(nvmlMemory_t));
static_assert(offsetof(NVML_ABI::Memory, total) == offsetof(nvmlMemory_t, total));
static_assert(offsetof(NVML_ABI::Memory, free) == offsetof(nvmlMemory_t, free));
static_assert(offsetof(NVML_ABI::Memory, used) == offsetof(nvmlMemory_t, used));
static_assert(sizeof(NVML_ABI::ProcessUtilization) == sizeof(nvmlProcessUtilizationSample_t));
static_assert(offsetof(NVML_ABI::ProcessUtilization, pid) ==
              offsetof(nvmlProcessUtilizationSample_t, pid));
static_assert(offsetof(NVML_ABI::ProcessUtilization, timestamp) ==
              offsetof(nvmlProcessUtilizationSample_t, timeStamp));
static_assert(offsetof(NVML_ABI::ProcessUtilization, sm) ==
              offsetof(nvmlProcessUtilizationSample_t, smUtil));
static_assert(offsetof(NVML_ABI::ProcessUtilization, memory) ==
              offsetof(nvmlProcessUtilizationSample_t, memUtil));
static_assert(offsetof(NVML_ABI::ProcessUtilization, encoder) ==
              offsetof(nvmlProcessUtilizationSample_t, encUtil));
static_assert(offsetof(NVML_ABI::ProcessUtilization, decoder) ==
              offsetof(nvmlProcessUtilizationSample_t, decUtil));
static_assert(sizeof(NVML_ABI::Device) == sizeof(nvmlDevice_t));
static_assert(std::is_invocable_r_v<nvmlReturn_t,
                                    decltype(&nvmlDeviceGetMemoryInfo),
                                    nvmlDevice_t,
                                    nvmlMemory_t*>);
static_assert(std::is_invocable_r_v<nvmlReturn_t,
                                    decltype(&nvmlDeviceGetProcessUtilization),
                                    nvmlDevice_t,
                                    nvmlProcessUtilizationSample_t*,
                                    unsigned int*,
                                    unsigned long long>);
#endif

class FakeSysfs
{
public:
  FakeSysfs()
  {
    m_root = std::filesystem::temp_directory_path() /
             ("kodi-gpu-telemetry-" + std::to_string(reinterpret_cast<uintptr_t>(this)));
    std::filesystem::remove_all(m_root);
    std::filesystem::create_directories(m_root / "dev/char");
    std::filesystem::create_directories(m_root / "devices");
    std::filesystem::create_directories(m_root / "bus/pci/drivers/amdgpu");
  }

  ~FakeSysfs() { std::filesystem::remove_all(m_root); }

  const std::filesystem::path& Root() const { return m_root; }

  std::filesystem::path AddDevice(uint32_t major,
                                  uint32_t minor,
                                  std::string_view bdf,
                                  std::string_view vendor = "0x1002",
                                  std::string_view driver = "amdgpu")
  {
    const auto device = m_root / "devices" / std::string{bdf};
    std::filesystem::create_directories(device);
    Write(device / "vendor", vendor);
    Write(device / "device", "0x747e");
    const auto charNode =
        m_root / "dev/char" / (std::to_string(major) + ":" + std::to_string(minor));
    std::filesystem::create_directories(charNode);
    std::filesystem::create_directory_symlink(std::filesystem::relative(device, charNode),
                                              charNode / "device");
    if (!driver.empty())
    {
      const auto driverPath = m_root / "bus/pci/drivers" / std::string{driver};
      std::filesystem::create_directories(driverPath);
      std::filesystem::create_directory_symlink(std::filesystem::relative(driverPath, device),
                                                device / "driver");
    }
    return device;
  }

  static void Write(const std::filesystem::path& path, std::string_view value)
  {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path);
    output << value << '\n';
  }

  static void AddValidMeasurements(const std::filesystem::path& device,
                                   std::string_view busy = "37",
                                   std::string_view used = "8589934592",
                                   std::string_view total = "17179869184")
  {
    Write(device / "gpu_busy_percent", busy);
    Write(device / "mem_info_vram_used", used);
    Write(device / "mem_info_vram_total", total);
    Write(device / "product_name", "AMD Test Adapter");
    const auto hwmon = device / "hwmon/hwmon8";
    Write(hwmon / "name", "amdgpu");
    Write(hwmon / "temp1_label", "junction");
    Write(hwmon / "temp1_input", "95000");
    Write(hwmon / "temp2_label", "edge");
    Write(hwmon / "temp2_input", "63500");
    Write(hwmon / "power1_label", "PPT");
    Write(hwmon / "power1_average", "44510000");
    Write(hwmon / "freq1_label", "sclk");
    Write(hwmon / "freq1_input", "2124000000");
    Write(hwmon / "freq2_label", "mclk");
    Write(hwmon / "freq2_input", "1218000000");
  }

  std::filesystem::path AddPmu(const std::filesystem::path& device,
                               std::string_view driver,
                               const std::vector<std::string>& events,
                               std::optional<std::string> explicitName = std::nullopt)
  {
    std::string bdf = device.filename().string();
    std::replace(bdf.begin(), bdf.end(), ':', '_');
    const auto pmu = m_root / "bus/event_source/devices" /
                     explicitName.value_or(std::string{driver} + "_" + bdf);
    std::filesystem::create_directories(pmu / "events");
    std::filesystem::create_directories(pmu / "format");
    Write(pmu / "type", "17");
    if (driver == "i915")
      Write(pmu / "cpumask", "2-3,8");
    Write(pmu / "format/config", "config:0-63");
    unsigned int config = 1;
    for (const auto& event : events)
      Write(
          pmu / "events" / event, "config=0x" +
                                      [&]
                                      {
                                        std::ostringstream stream;
                                        stream << std::hex << config++;
                                        return stream.str();
                                      }());
    return pmu;
  }

  std::filesystem::path AddXePmu(const std::filesystem::path& device)
  {
    std::string bdf = device.filename().string();
    std::replace(bdf.begin(), bdf.end(), ':', '_');
    const auto pmu = m_root / "bus/event_source/devices" / ("xe_" + bdf);
    std::filesystem::create_directories(pmu / "events");
    std::filesystem::create_directories(pmu / "format");
    Write(pmu / "type", "21");
    Write(pmu / "events/engine-active-ticks", "event=0x2");
    Write(pmu / "events/engine-total-ticks", "event=0x3");
    Write(pmu / "format/event", "config:0-11");
    Write(pmu / "format/engine_class", "config:20-27");
    Write(pmu / "format/engine_instance", "config:12-19");
    Write(pmu / "format/gt", "config:60-63");
    return pmu;
  }

private:
  std::filesystem::path m_root;
};

struct PmuHarness
{
  int nextFd{10};
  unsigned int openCount{};
  unsigned int openAttempts{};
  unsigned int closeCount{};
  std::vector<int> closedFds;
  std::chrono::steady_clock::time_point currentTime{};
  std::map<int, std::vector<IntelPmuReading>> readings;
  std::map<uint64_t, std::vector<IntelPmuReading>> samplesByConfig;
  std::map<int, size_t> positions;
  std::vector<std::pair<uint32_t, uint64_t>> openedConfigs;
  std::vector<std::vector<XePmuReading>> xeSequences;
  std::vector<XePmuEngine> xeEngines{{0, 0, 0}, {0, 2, 0}};
  std::map<int, size_t> xePositions;
  std::map<int, size_t> xeSequenceByFd;
  unsigned int openGroupCount{};
  unsigned int xeQueryCount{};

  IntelPmuSyscalls Calls()
  {
    return {[this](uint32_t type, uint64_t config, int cpu)
            {
              ++openAttempts;
              EXPECT_GE(cpu, 0);
              openedConfigs.emplace_back(type, config);
              const int fd = nextFd++;
              ++openCount;
              readings[fd] = samplesByConfig[config];
              return fd;
            },
            [this](int fd, IntelPmuReading& reading)
            {
              auto& values = readings[fd];
              auto& position = positions[fd];
              if (position >= values.size())
                return false;
              reading = values[position++];
              return true;
            },
            [this](int fd)
            {
              ++closeCount;
              closedFds.push_back(fd);
            },
            [this](const LinuxDrmDevice&) -> std::optional<std::vector<XePmuEngine>>
            {
              ++xeQueryCount;
              return xeEngines;
            },
            [this](uint32_t type, uint64_t active, uint64_t total,
                   int cpu) -> std::optional<std::pair<int, int>>
            {
              EXPECT_GE(cpu, 0);
              openedConfigs.emplace_back(type, active);
              openedConfigs.emplace_back(type, total);
              const int leader = nextFd++;
              const int member = nextFd++;
              ++openCount;
              xeSequenceByFd[leader] = openGroupCount;
              ++openGroupCount;
              return std::pair{leader, member};
            },
            [this](int leader, int, XePmuReading& reading)
            {
              const auto sequence = xeSequenceByFd.find(leader);
              if (sequence == xeSequenceByFd.end() || sequence->second >= xeSequences.size())
                return false;
              auto& position = xePositions[leader];
              if (position >= xeSequences[sequence->second].size())
                return false;
              reading = xeSequences[sequence->second][position++];
              return true;
            },
            [this] { return currentTime; }};
  }
};

constexpr auto VulkanContext(GraphicsPhysicalDeviceIdentity physical)
{
  return GraphicsExecutionContextIdentity{GraphicsBackendType::VULKAN, physical, 41};
}

GpuTelemetryDeviceAuthority Authority(GraphicsPhysicalDeviceIdentity physical,
                                      uint64_t generation = 1)
{
  return {VulkanContext(physical), 7, generation, generation};
}

DrmClientFdInfo ClientFd(std::string driver,
                         std::string pci,
                         uint64_t id,
                         std::optional<uint64_t> gfx,
                         std::optional<uint64_t> dec = std::nullopt,
                         std::optional<uint64_t> enc = std::nullopt,
                         uint32_t capacity = 1)
{
  DrmClientFdInfo client{std::move(driver), std::move(pci), id, {}};
  if (gfx)
    client.engines.emplace("gfx",
                           DrmEngineCounter{.cumulativeNanoseconds = *gfx, .capacity = capacity});
  if (dec)
    client.engines.emplace("dec",
                           DrmEngineCounter{.cumulativeNanoseconds = *dec, .capacity = capacity});
  if (enc)
    client.engines.emplace("enc",
                           DrmEngineCounter{.cumulativeNanoseconds = *enc, .capacity = capacity});
  return client;
}

QualifiedDrmClient Qualify(DrmClientFdInfo client,
                           GraphicsPhysicalDeviceIdentity physical =
                               GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128))
{
  return {std::move(client.driver), std::move(client.pciAddress), physical, client.clientId,
          std::move(client.engines)};
}
} // namespace

TEST(TestGpuTelemetryLinux, ResolvesExactMultiGpuIdentityAndNodeAliases)
{
  FakeSysfs sysfs;
  const auto dedicated = sysfs.AddDevice(226, 128, "pci0000:00/0000:03:00.0");
  const auto integrated = sysfs.AddDevice(226, 129, "pci0000:00/0000:15:00.0");
  FakeSysfs::AddValidMeasurements(dedicated, "51");
  FakeSysfs::AddValidMeasurements(integrated, "0");
  const auto charAlias = sysfs.Root() / "dev/char/226:1";
  std::filesystem::create_directories(charAlias);
  std::filesystem::create_directory_symlink(std::filesystem::relative(dedicated, charAlias),
                                            charAlias / "device");

  const auto renderIdentity = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
  const auto cardIdentity = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 1);
  LinuxDrmDeviceResolver resolver{sysfs.Root()};
  const auto renderDevice = resolver.Resolve(renderIdentity);
  const auto cardDevice = resolver.Resolve(cardIdentity);
  ASSERT_TRUE(renderDevice);
  ASSERT_TRUE(cardDevice);
  EXPECT_EQ(renderDevice->sysfsDevice, cardDevice->sysfsDevice);

  AmdGpuTelemetryProvider provider{sysfs.Root()};
  const auto snapshot = provider.Collect(Authority(renderIdentity));
  ASSERT_TRUE(snapshot);
  EXPECT_EQ(snapshot->executionContext.physicalDevice, renderIdentity);
  ASSERT_TRUE(snapshot->deviceGpuUtilisationPercent.IsAvailable());
  EXPECT_DOUBLE_EQ(*snapshot->deviceGpuUtilisationPercent.value, 51.0);
}

TEST(TestGpuTelemetryLinux, RejectsUnknownNonAmdAndDisappearingDevices)
{
  FakeSysfs sysfs;
  const auto identity = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 129);
  const auto nonAmd = sysfs.AddDevice(226, 129, "pci0000:00/0000:15:00.0", "0x8086");
  EXPECT_FALSE(LinuxDrmDeviceResolver{sysfs.Root()}.Resolve({}));
  AmdGpuTelemetryProvider provider{sysfs.Root()};
  EXPECT_FALSE(provider.Collect(Authority(identity)));

  std::filesystem::remove_all(nonAmd);
  EXPECT_FALSE(LinuxDrmDeviceResolver{sysfs.Root()}.Resolve(identity));

  const auto wrongDriverIdentity = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 130);
  sysfs.AddDevice(226, 130, "pci0000:00/0000:16:00.0", "0x1002", "other");
  EXPECT_FALSE(provider.Collect(Authority(wrongDriverIdentity)));
}

TEST(TestGpuTelemetryLinux, CollectsQualifiedSensorsAndConvertsUnits)
{
  FakeSysfs sysfs;
  const auto device = sysfs.AddDevice(226, 128, "pci0000:00/0000:03:00.0");
  FakeSysfs::AddValidMeasurements(device);
  const auto snapshot = AmdGpuTelemetryProvider{sysfs.Root()}.Collect(
      Authority(GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128)));
  ASSERT_TRUE(snapshot);
  EXPECT_EQ(snapshot->deviceName.value, "AMD Test Adapter");
  EXPECT_DOUBLE_EQ(*snapshot->deviceGpuUtilisationPercent.value, 37.0);
  EXPECT_DOUBLE_EQ(*snapshot->vramUtilisationPercent.value, 50.0);
  EXPECT_DOUBLE_EQ(*snapshot->temperatureCelsius.value, 63.5);
  EXPECT_DOUBLE_EQ(*snapshot->powerWatts.value, 44.51);
  EXPECT_EQ(*snapshot->graphicsClockHertz.value, 2'124'000'000ULL);
  EXPECT_EQ(*snapshot->memoryClockHertz.value, 1'218'000'000ULL);

  const auto routed = LinuxGpuTelemetryProvider{sysfs.Root(), "/missing/libnvidia-ml.so.1"}.Collect(
      Authority(GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128)));
  ASSERT_TRUE(routed);
  EXPECT_DOUBLE_EQ(*routed->deviceGpuUtilisationPercent.value, 37.0);
  EXPECT_DOUBLE_EQ(*routed->temperatureCelsius.value, 63.5);
}

TEST(TestGpuTelemetryLinux, SelectsIntelProviderFromExactPhysicalAuthority)
{
  FakeSysfs sysfs;
  const auto dedicated = sysfs.AddDevice(226, 130, "pci0000:00/0000:03:00.0", "0x8086", "i915");
  const auto integrated = sysfs.AddDevice(226, 131, "pci0000:00/0000:00:02.0", "0x8086", "i915");
  FakeSysfs::Write(dedicated / "product_name", "Intel Discrete Test GPU");
  FakeSysfs::Write(dedicated / "gpu_busy_percent", "0");
  FakeSysfs::Write(dedicated / "mem_info_vram_used", "0");
  FakeSysfs::Write(dedicated / "mem_info_vram_total", "4294967296");
  FakeSysfs::Write(dedicated / "gt/gt0/rps_act_freq_mhz", "750");
  FakeSysfs::Write(dedicated / "hwmon/hwmon5/name", "i915");
  FakeSysfs::Write(dedicated / "hwmon/hwmon5/temp1_input", "42375");
  FakeSysfs::Write(integrated / "gpu_busy_percent", "91");
  const auto identity = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 130);
  const auto snapshot =
      LinuxGpuTelemetryProvider{sysfs.Root(), "/missing/libnvidia-ml.so.1"}.Collect(
          Authority(identity));
  ASSERT_TRUE(snapshot);
  EXPECT_EQ(snapshot->executionContext.physicalDevice, identity);
  EXPECT_EQ(snapshot->deviceName.value, "Intel Discrete Test GPU");
  EXPECT_EQ(snapshot->deviceGpuUtilisationPercent.state,
            GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
  EXPECT_EQ(snapshot->utilisationSemantics, GpuUtilisationSemantics::BUSIEST_ENGINE);
  EXPECT_EQ(*snapshot->vramUsedBytes.value, 0U);
  EXPECT_DOUBLE_EQ(*snapshot->temperatureCelsius.value, 42.375);
  EXPECT_EQ(*snapshot->graphicsClockHertz.value, 750'000'000U);
  EXPECT_EQ(snapshot->powerWatts.state, GpuMeasurementState::UNSUPPORTED);

  const auto integratedSnapshot = IntelGpuTelemetryProvider{sysfs.Root()}.Collect(
      Authority(GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 131)));
  ASSERT_TRUE(integratedSnapshot);
  EXPECT_EQ(integratedSnapshot->deviceGpuUtilisationPercent.state,
            GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
  EXPECT_EQ(integratedSnapshot->vramTotalBytes.state, GpuMeasurementState::UNSUPPORTED);
}

TEST(TestGpuTelemetryLinux, IntelPmuDiscoversExactDeviceAndReportsBusiestEngine)
{
  FakeSysfs sysfs;
  const auto gpu0 = sysfs.AddDevice(226, 130, "pci0000:00/0000:03:00.0", "0x8086", "i915");
  const auto gpu1 = sysfs.AddDevice(226, 131, "pci0000:00/0000:04:00.0", "0x8086", "i915");
  const auto pmu = sysfs.AddPmu(gpu0, "i915", {"rcs0-busy", "vcs0-busy", "vecs0-busy"});
  static_cast<void>(gpu1);

  PmuHarness harness;
  harness.samplesByConfig[1] = {{0, 1000, 1000}, {200, 3000, 2000}};
  harness.samplesByConfig[2] = {{0, 1000, 1000}, {500, 3000, 2000}};
  harness.samplesByConfig[3] = {{0, 1000, 1000}, {0, 3000, 2000}};
  const auto physical = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 130);
  const auto device = LinuxDrmDeviceResolver{sysfs.Root()}.Resolve(physical);
  ASSERT_TRUE(device);
  EXPECT_FALSE(std::filesystem::exists(pmu / "device"));
  IntelPmuCollector collector{sysfs.Root(), harness.Calls()};
  EXPECT_EQ(collector.Collect(*device, Authority(physical)).state,
            GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
  const auto busiest = collector.Collect(*device, Authority(physical));
  ASSERT_TRUE(busiest.IsAvailable());
  EXPECT_DOUBLE_EQ(*busiest.value, 50.0);
  EXPECT_EQ(harness.openCount, 3U);
  EXPECT_EQ(harness.openedConfigs[0], (std::pair<uint32_t, uint64_t>{17, 1}));
  static_cast<void>(collector.Collect(*device, Authority(physical)));
  EXPECT_EQ(harness.openCount, 3U); // descriptors remain open across samples
  collector.Reset();
  EXPECT_EQ(harness.closeCount, 3U);
  collector.Reset();
  EXPECT_EQ(harness.closeCount, 3U);

  auto replacement = Authority(physical, 2);
  const auto changed = collector.Collect(*device, replacement);
  EXPECT_EQ(changed.state, GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
  EXPECT_EQ(harness.closeCount, 3U);
}

TEST(TestGpuTelemetryLinux, IntelPmuUsesIntegratedI915NameAndExactQualifiedDiscreteName)
{
  FakeSysfs sysfs;
  const auto igpu = sysfs.AddDevice(226, 130, "pci0000:00/0000:00:02.0", "0x8086", "i915");
  const auto dgpu = sysfs.AddDevice(226, 131, "pci0000:00/0000:03:00.0", "0x8086", "i915");
  const auto integratedPmu = sysfs.AddPmu(igpu, "i915", {"rcs0-busy"}, "i915");
  const auto discretePmu = sysfs.AddPmu(dgpu, "i915", {"rcs0-busy"});
  EXPECT_FALSE(std::filesystem::exists(integratedPmu / "device"));
  EXPECT_FALSE(std::filesystem::exists(discretePmu / "device"));
  const auto igpuId = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 130);
  const auto dgpuId = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 131);
  const auto igpuDevice = LinuxDrmDeviceResolver{sysfs.Root()}.Resolve(igpuId);
  const auto dgpuDevice = LinuxDrmDeviceResolver{sysfs.Root()}.Resolve(dgpuId);
  ASSERT_TRUE(igpuDevice);
  ASSERT_TRUE(dgpuDevice);

  PmuHarness integratedHarness;
  integratedHarness.samplesByConfig[1] = {{0, 100, 100}, {0, 200, 200}};
  IntelPmuCollector integrated{sysfs.Root(), integratedHarness.Calls()};
  EXPECT_FALSE(integrated.Collect(*igpuDevice, Authority(igpuId)).IsAvailable());
  ASSERT_TRUE(integrated.Collect(*igpuDevice, Authority(igpuId)).IsAvailable());
  EXPECT_EQ(integratedHarness.openCount, 1U);
  EXPECT_EQ(integratedHarness.closeCount, 0U);

  PmuHarness discreteHarness;
  discreteHarness.samplesByConfig[1] = {{0, 100, 100}, {0, 200, 200}};
  IntelPmuCollector discrete{sysfs.Root(), discreteHarness.Calls()};
  EXPECT_FALSE(discrete.Collect(*dgpuDevice, Authority(dgpuId)).IsAvailable());
  ASSERT_TRUE(discrete.Collect(*dgpuDevice, Authority(dgpuId)).IsAvailable());
  EXPECT_EQ(discreteHarness.openCount, 1U);
}

TEST(TestGpuTelemetryLinux, IntelPmuRejectsWrongBdfAndAmbiguousIntegratedIdentity)
{
  FakeSysfs sysfs;
  const auto integrated = sysfs.AddDevice(226, 130, "pci0000:00/0000:00:02.0", "0x8086", "i915");
  const auto other = sysfs.AddDevice(226, 131, "pci0000:00/0000:04:00.0", "0x8086", "i915");
  sysfs.AddPmu(other, "i915", {"rcs0-busy"});
  sysfs.AddPmu(integrated, "i915", {"rcs0-busy"}, "i915");
  sysfs.AddPmu(integrated, "i915", {"rcs0-busy"});
  const auto id = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 130);
  const auto device = LinuxDrmDeviceResolver{sysfs.Root()}.Resolve(id);
  ASSERT_TRUE(device);
  PmuHarness harness;
  IntelPmuCollector collector{sysfs.Root(), harness.Calls()};
  EXPECT_FALSE(collector.Collect(*device, Authority(id)).IsAvailable());
  EXPECT_EQ(harness.openAttempts, 0U);
}

TEST(TestGpuTelemetryLinux, IntelPmuRetriesFailedInitializationWithBackoffAndClosesOnDestruction)
{
  FakeSysfs sysfs;
  const auto gpu = sysfs.AddDevice(226, 130, "pci0000:00/0000:03:00.0", "0x8086", "i915");
  sysfs.AddPmu(gpu, "i915", {"rcs0-busy", "vcs0-busy"});
  const auto id = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 130);
  const auto device = LinuxDrmDeviceResolver{sysfs.Root()}.Resolve(id);
  ASSERT_TRUE(device);
  PmuHarness harness;
  auto calls = harness.Calls();
  calls.open = [&harness](uint32_t, uint64_t, int)
  {
    ++harness.openAttempts;
    return -1;
  };
  {
    IntelPmuCollector collector{sysfs.Root(), std::move(calls)};
    EXPECT_FALSE(collector.Collect(*device, Authority(id)).IsAvailable());
    const auto attempts = harness.openAttempts;
    EXPECT_FALSE(collector.Collect(*device, Authority(id)).IsAvailable());
    EXPECT_EQ(harness.openAttempts, attempts);
    harness.currentTime += std::chrono::seconds(1);
    EXPECT_FALSE(collector.Collect(*device, Authority(id)).IsAvailable());
    EXPECT_EQ(harness.openAttempts, attempts + 1);
  }
  EXPECT_TRUE(harness.closedFds.empty());

  harness.currentTime = {};
  harness.samplesByConfig[1] = {{0, 100, 100}, {50, 200, 200}};
  harness.samplesByConfig[2] = {{0, 100, 100}, {0, 200, 200}};
  auto successCalls = harness.Calls();
  {
    IntelPmuCollector collector{sysfs.Root(), std::move(successCalls)};
    EXPECT_FALSE(collector.Collect(*device, Authority(id)).IsAvailable());
    ASSERT_TRUE(collector.Collect(*device, Authority(id)).IsAvailable());
  }
  EXPECT_EQ(harness.closedFds.size(), 2U);
  EXPECT_NE(harness.closedFds[0], harness.closedFds[1]);
}

TEST(TestGpuTelemetryLinux, IntelPmuRequiresCompleteEngineCoverage)
{
  FakeSysfs sysfs;
  const auto gpu = sysfs.AddDevice(226, 130, "pci0000:00/0000:03:00.0", "0x8086", "i915");
  sysfs.AddPmu(gpu, "i915", {"rcs0-busy", "vcs0-busy"});
  const auto physical = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 130);
  const auto device = LinuxDrmDeviceResolver{sysfs.Root()}.Resolve(physical);
  ASSERT_TRUE(device);

  PmuHarness harness;
  harness.samplesByConfig[1] = {{0, 1000, 1000}, {250, 3000, 3000}};
  auto calls = harness.Calls();
  calls.open = [&harness](uint32_t type, uint64_t config, int cpu)
  {
    EXPECT_EQ(cpu, 2);
    if (config == 2)
      return -1;
    harness.openedConfigs.emplace_back(type, config);
    const int fd = harness.nextFd++;
    ++harness.openCount;
    harness.readings[fd] = harness.samplesByConfig[config];
    return fd;
  };
  IntelPmuCollector collector{sysfs.Root(), std::move(calls)};
  static_cast<void>(collector.Collect(*device, Authority(physical)));
  const auto busiest = collector.Collect(*device, Authority(physical));
  EXPECT_FALSE(busiest.IsAvailable());
  EXPECT_EQ(harness.openCount, 1U);
  EXPECT_EQ(harness.closeCount, 1U);
}

TEST(TestGpuTelemetryLinuxIntelPmu, PermissionDenialAndTopologyChangeCloseDescriptors)
{
  FakeSysfs sysfs;
  const auto gpu = sysfs.AddDevice(226, 130, "pci0000:00/0000:03:00.0", "0x8086", "xe");
  const auto pmu = sysfs.AddXePmu(gpu);
  const auto physical = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 130);
  const auto device = LinuxDrmDeviceResolver{sysfs.Root()}.Resolve(physical);
  ASSERT_TRUE(device);

  PmuHarness denied;
  auto calls = denied.Calls();
  calls.openXeGroup = [](uint32_t, uint64_t, uint64_t, int) -> std::optional<std::pair<int, int>>
  { return std::nullopt; };
  IntelPmuCollector inaccessible{sysfs.Root(), std::move(calls)};
  EXPECT_EQ(inaccessible.Collect(*device, Authority(physical)).state,
            GpuMeasurementState::TEMPORARILY_UNAVAILABLE);

  PmuHarness harness;
  harness.xeSequences = {
      {{0, 0, 1000, 1000}, {100, 200, 2000, 2000}},
      {{0, 0, 1000, 1000}, {180, 200, 2000, 2000}},
  };
  IntelPmuCollector collector{sysfs.Root(), harness.Calls()};
  static_cast<void>(collector.Collect(*device, Authority(physical)));
  EXPECT_DOUBLE_EQ(*collector.Collect(*device, Authority(physical)).value, 90.0);
  EXPECT_EQ(harness.xeQueryCount, 1U); // no DRM open/ioctl on ordinary sample intervals
  ASSERT_EQ(harness.openedConfigs.size(), 4U);
  EXPECT_EQ(harness.openedConfigs[0], (std::pair<uint32_t, uint64_t>{21, 2}));
  EXPECT_EQ(harness.openedConfigs[2], (std::pair<uint32_t, uint64_t>{21, (2ULL << 20) | 2}));
  harness.xeEngines.push_back({1, 1, 0});
  harness.currentTime += std::chrono::seconds(30);
  EXPECT_EQ(collector.Collect(*device, Authority(physical)).state,
            GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
  EXPECT_EQ(harness.xeQueryCount, 2U);
  EXPECT_EQ(harness.closeCount, 4U);
  static_cast<void>(pmu);
}

TEST(TestGpuTelemetryLinuxIntelPmu, XeInvalidEngineRatioInvalidatesCompleteBusiestEngineSample)
{
  FakeSysfs sysfs;
  const auto gpu = sysfs.AddDevice(226, 130, "pci0000:00/0000:03:00.0", "0x8086", "xe");
  sysfs.AddXePmu(gpu);
  const auto physical = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 130);
  const auto device = LinuxDrmDeviceResolver{sysfs.Root()}.Resolve(physical);
  ASSERT_TRUE(device);

  PmuHarness harness;
  harness.xeSequences = {
      {{100, 200, 1000, 1000}, {150, 300, 2000, 2000}}, // valid 50% engine
      {{100, 200, 1000, 1000}, {220, 300, 2000, 2000}}, // invalid 120% engine
  };
  IntelPmuCollector collector{sysfs.Root(), harness.Calls()};
  EXPECT_EQ(collector.Collect(*device, Authority(physical)).state,
            GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
  const auto busiest = collector.Collect(*device, Authority(physical));
  EXPECT_FALSE(busiest.IsAvailable());
  EXPECT_EQ(busiest.state, GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
  EXPECT_EQ(harness.closeCount, 4U);
}

TEST(TestGpuTelemetryLinuxIntelPmu, TemporaryReadFailurePreservesCoverageUntilNewTopologyQualifies)
{
  FakeSysfs sysfs;
  const auto gpu = sysfs.AddDevice(226, 130, "pci0000:00/0000:03:00.0", "0x8086", "xe");
  sysfs.AddXePmu(gpu);
  const auto physical = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 130);
  const auto device = LinuxDrmDeviceResolver{sysfs.Root()}.Resolve(physical);
  ASSERT_TRUE(device);

  PmuHarness harness;
  harness.xeSequences = {{{0, 0, 1000, 1000}}, {{0, 0, 1000, 1000}}};
  IntelPmuCollector collector{sysfs.Root(), harness.Calls()};
  std::optional<uint64_t> coverage;
  EXPECT_EQ(collector.Collect(*device, Authority(physical), &coverage).state,
            GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
  ASSERT_TRUE(coverage);
  const auto qualifiedCoverage = coverage;

  EXPECT_EQ(collector.Collect(*device, Authority(physical), &coverage).state,
            GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
  EXPECT_EQ(coverage, qualifiedCoverage);
  EXPECT_EQ(collector.Collect(*device, Authority(physical), &coverage).state,
            GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
  EXPECT_EQ(coverage, qualifiedCoverage);

  harness.xeEngines.push_back({1, 1, 0});
  harness.xeSequences.push_back({{0, 0, 1000, 1000}});
  harness.currentTime += std::chrono::seconds(1);
  EXPECT_EQ(collector.Collect(*device, Authority(physical), &coverage).state,
            GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
  ASSERT_TRUE(coverage);
  EXPECT_NE(coverage, qualifiedCoverage);
}

TEST(TestGpuTelemetryLinux, ConvertsIntelEnergyToIntervalAveragePowerSafely)
{
  const auto power = IntelPowerFromEnergyDelta(50'000, std::chrono::seconds(1));
  ASSERT_TRUE(power.IsAvailable());
  EXPECT_DOUBLE_EQ(*power.value, 0.05);
  const auto zero = IntelPowerFromEnergyDelta(0, std::chrono::seconds(1));
  ASSERT_TRUE(zero.IsAvailable());
  EXPECT_DOUBLE_EQ(*zero.value, 0.0);
  EXPECT_EQ(IntelPowerFromEnergyDelta(100, std::chrono::nanoseconds::zero()).state,
            GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
  EXPECT_EQ(IntelPowerFromEnergyDelta(UINT64_MAX, std::chrono::nanoseconds(1)).state,
            GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
}

TEST(TestGpuTelemetryLinux, IntelEnergyBaselineRejectsSupersededDeviceAuthority)
{
  FakeSysfs sysfs;
  const auto device = sysfs.AddDevice(226, 130, "pci0000:00/0000:03:00.0", "0x8086", "i915");
  FakeSysfs::Write(device / "hwmon/hwmon4/name", "i915");
  FakeSysfs::Write(device / "hwmon/hwmon4/energy1_input", "100000");
  const auto physical = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 130);
  const auto firstAuthority = Authority(physical, 21);
  IntelGpuTelemetryProvider provider{sysfs.Root()};
  const auto first = provider.Collect(firstAuthority);
  ASSERT_TRUE(first);
  EXPECT_EQ(first->powerWatts.state, GpuMeasurementState::TEMPORARILY_UNAVAILABLE);

  FakeSysfs::Write(device / "hwmon/hwmon4/energy1_input", "200000");
  const auto replacementAuthority = Authority(physical, 22);
  const auto replacement = provider.Collect(replacementAuthority);
  ASSERT_TRUE(replacement);
  EXPECT_EQ(replacement->powerWatts.state, GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
}

TEST(TestGpuTelemetryLinux, I915LegacyActualClockUsesOnlyResolvedCard)
{
  FakeSysfs sysfs;
  const auto device = sysfs.AddDevice(226, 134, "pci0000:00/0000:00:02.0", "0x8086", "i915");
  const auto other = sysfs.AddDevice(226, 135, "pci0000:00/0000:03:00.0", "0x8086", "i915");
  FakeSysfs::Write(device / "drm/card1/gt_act_freq_mhz", "1100");
  FakeSysfs::Write(device / "drm/card1/gt_cur_freq_mhz", "350");
  FakeSysfs::Write(other / "drm/card2/gt_act_freq_mhz", "900");
  const auto authority = Authority(GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 134));
  IntelGpuTelemetryProvider provider{sysfs.Root()};
  auto snapshot = provider.Collect(authority);
  ASSERT_TRUE(snapshot);
  ASSERT_TRUE(snapshot->graphicsClockHertz.IsAvailable());
  EXPECT_EQ(*snapshot->graphicsClockHertz.value, 1'100'000'000U);

  FakeSysfs::Write(device / "drm/card3/gt_act_freq_mhz", "800");
  snapshot = provider.Collect(authority);
  ASSERT_TRUE(snapshot);
  EXPECT_FALSE(snapshot->graphicsClockHertz.IsAvailable());

  FakeSysfs::Write(device / "gt/gt0/rps_act_freq_mhz", "950");
  snapshot = provider.Collect(authority);
  ASSERT_TRUE(snapshot);
  ASSERT_TRUE(snapshot->graphicsClockHertz.IsAvailable());
  EXPECT_EQ(*snapshot->graphicsClockHertz.value, 950'000'000U);
  FakeSysfs::Write(device / "gt/gt1/rps_act_freq_mhz", "900");
  snapshot = provider.Collect(authority);
  ASSERT_TRUE(snapshot);
  EXPECT_FALSE(snapshot->graphicsClockHertz.IsAvailable());
}

TEST(TestGpuTelemetryLinux, XeClockRequiresConsistentAllTileAndGtObservation)
{
  FakeSysfs sysfs;
  const auto device = sysfs.AddDevice(226, 134, "pci0000:00/0000:03:00.0", "0x8086", "xe");
  FakeSysfs::Write(device / "tile0/gt0/freq0/act_freq", "900");
  FakeSysfs::Write(device / "tile1/gt0/freq0/act_freq", "850");
  const auto authority = Authority(GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 134));
  IntelGpuTelemetryProvider provider{sysfs.Root()};
  auto snapshot = provider.Collect(authority);
  ASSERT_TRUE(snapshot);
  EXPECT_EQ(snapshot->graphicsClockHertz.state, GpuMeasurementState::TEMPORARILY_UNAVAILABLE);

  FakeSysfs::Write(device / "tile1/gt0/freq0/act_freq", "900");
  snapshot = provider.Collect(authority);
  ASSERT_TRUE(snapshot);
  ASSERT_TRUE(snapshot->graphicsClockHertz.IsAvailable());
  EXPECT_EQ(*snapshot->graphicsClockHertz.value, 900'000'000U);
}

#if defined(KODI_TEST_NVML_MOCK_LIBRARY)
TEST(TestGpuTelemetryLinux, NvmlDynamicProviderUsesExactPciIdentityAndNativeUnits)
{
  FakeSysfs sysfs;
  const auto selected = sysfs.AddDevice(226, 132, "pci0000:00/0000:03:00.0", "0x10de", "nvidia");
  sysfs.AddDevice(226, 133, "pci0000:00/0000:04:00.0", "0x10de", "nvidia");
  FakeSysfs::Write(selected / "product_name", "NVML should supply the model");
  NvidiaGpuTelemetryProvider provider{sysfs.Root(), KODI_TEST_NVML_MOCK_LIBRARY};
  const auto authority = Authority(GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 132));
  const auto baseline = provider.Collect(authority);
  ASSERT_TRUE(baseline);
  EXPECT_EQ(baseline->kodiVideoEngineUtilisationPercent.state,
            GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
  const auto snapshot = provider.Collect(authority);
  ASSERT_TRUE(snapshot);
  EXPECT_EQ(snapshot->executionContext.physicalDevice,
            GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 132));
  EXPECT_EQ(snapshot->deviceName.value, "NVIDIA Mock GPU");
  EXPECT_DOUBLE_EQ(*snapshot->deviceGpuUtilisationPercent.value, 44.0);
  EXPECT_EQ(*snapshot->vramUsedBytes.value, 2ULL * 1024 * 1024 * 1024);
  EXPECT_DOUBLE_EQ(*snapshot->vramUtilisationPercent.value, 25.0);
  EXPECT_DOUBLE_EQ(*snapshot->temperatureCelsius.value, 61.0);
  EXPECT_DOUBLE_EQ(*snapshot->powerWatts.value, 123.45);
  EXPECT_EQ(*snapshot->graphicsClockHertz.value, 1'777'000'000ULL);
  EXPECT_EQ(*snapshot->memoryClockHertz.value, 1'001'000'000ULL);
  EXPECT_EQ(snapshot->kodiGraphicsUtilisationPercent.state, GpuMeasurementState::UNSUPPORTED);
  ASSERT_TRUE(snapshot->kodiVideoEngineUtilisationPercent.IsAvailable());
  EXPECT_DOUBLE_EQ(*snapshot->kodiVideoEngineUtilisationPercent.value, 33.0);
  const auto noNewSample = provider.Collect(authority);
  ASSERT_TRUE(noNewSample);
  EXPECT_EQ(noNewSample->kodiVideoEngineUtilisationPercent.state,
            GpuMeasurementState::TEMPORARILY_UNAVAILABLE);

  provider.ResetProcessBaseline();
  const auto sessionBaseline = provider.Collect(authority);
  ASSERT_TRUE(sessionBaseline);
  EXPECT_EQ(sessionBaseline->kodiVideoEngineUtilisationPercent.state,
            GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
  const auto newSessionSample = provider.Collect(authority);
  ASSERT_TRUE(newSessionSample);
  EXPECT_DOUBLE_EQ(*newSessionSample->kodiVideoEngineUtilisationPercent.value, 33.0);

  const auto wrongDevice =
      Authority(GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 133));
  EXPECT_FALSE(provider.Collect(wrongDevice));
}

TEST(TestGpuTelemetryLinux, NvmlOptionalSymbolsAndRequiredIdentitySymbolDegradeIndependently)
{
  FakeSysfs sysfs;
  const auto device = sysfs.AddDevice(226, 132, "pci0000:00/0000:03:00.0", "0x10de", "nvidia");
  const auto authority = Authority(GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 132));
  NvidiaGpuTelemetryProvider partial{sysfs.Root(), KODI_TEST_NVML_MOCK_PARTIAL_LIBRARY};
  const auto snapshot = partial.Collect(authority);
  ASSERT_TRUE(snapshot);
  EXPECT_TRUE(snapshot->deviceGpuUtilisationPercent.IsAvailable());
  EXPECT_TRUE(snapshot->vramUsedBytes.IsAvailable());
  EXPECT_EQ(snapshot->temperatureCelsius.state, GpuMeasurementState::UNSUPPORTED);
  EXPECT_EQ(snapshot->powerWatts.state, GpuMeasurementState::UNSUPPORTED);
  EXPECT_EQ(snapshot->graphicsClockHertz.state, GpuMeasurementState::UNSUPPORTED);

  NvidiaGpuTelemetryProvider noHandle{sysfs.Root(), KODI_TEST_NVML_MOCK_NO_HANDLE_LIBRARY};
  EXPECT_FALSE(noHandle.Collect(authority));
  NvidiaGpuTelemetryProvider absent{sysfs.Root(), "/missing/libnvidia-ml.so.1"};
  EXPECT_FALSE(absent.Collect(authority));
}

TEST(TestGpuTelemetryLinux, NvmlInitializationDeviceLossAndPermissionFailuresAreContained)
{
  FakeSysfs sysfs;
  sysfs.AddDevice(226, 132, "pci0000:00/0000:03:00.0", "0x10de", "nvidia");
  const auto authority = Authority(GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 132));

  ASSERT_EQ(setenv("KODI_TEST_NVML_INIT_FAILURE", "1", 1), 0);
  {
    NvidiaGpuTelemetryProvider provider{sysfs.Root(), KODI_TEST_NVML_MOCK_LIBRARY};
    EXPECT_FALSE(provider.Collect(authority));
  }
  ASSERT_EQ(unsetenv("KODI_TEST_NVML_INIT_FAILURE"), 0);

  ASSERT_EQ(setenv("KODI_TEST_NVML_GPU_LOST", "1", 1), 0);
  {
    NvidiaGpuTelemetryProvider provider{sysfs.Root(), KODI_TEST_NVML_MOCK_LIBRARY};
    EXPECT_FALSE(provider.Collect(authority));
  }
  ASSERT_EQ(unsetenv("KODI_TEST_NVML_GPU_LOST"), 0);

  ASSERT_EQ(setenv("KODI_TEST_NVML_POWER_PERMISSION", "1", 1), 0);
  {
    NvidiaGpuTelemetryProvider provider{sysfs.Root(), KODI_TEST_NVML_MOCK_LIBRARY};
    const auto snapshot = provider.Collect(authority);
    ASSERT_TRUE(snapshot);
    EXPECT_TRUE(snapshot->deviceGpuUtilisationPercent.IsAvailable());
    EXPECT_EQ(snapshot->powerWatts.state, GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
  }
  ASSERT_EQ(unsetenv("KODI_TEST_NVML_POWER_PERMISSION"), 0);
}

TEST(TestGpuTelemetryLinux, NvmlInitializationRetryIsBackedOffAndRecovers)
{
  FakeSysfs sysfs;
  sysfs.AddDevice(226, 132, "pci0000:00/0000:03:00.0", "0x10de", "nvidia");
  const auto authority = Authority(GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 132));
  void* mock = dlopen(KODI_TEST_NVML_MOCK_LIBRARY, RTLD_NOW | RTLD_LOCAL);
  ASSERT_NE(mock, nullptr);
  auto count = reinterpret_cast<unsigned int (*)()>(dlsym(mock, "kodiNvmlMockInitCalls"));
  auto reset = reinterpret_cast<void (*)()>(dlsym(mock, "kodiNvmlMockResetInitCalls"));
  auto shutdownCount =
      reinterpret_cast<unsigned int (*)()>(dlsym(mock, "kodiNvmlMockShutdownCalls"));
  auto resetShutdown = reinterpret_cast<void (*)()>(dlsym(mock, "kodiNvmlMockResetShutdownCalls"));
  ASSERT_NE(count, nullptr);
  ASSERT_NE(reset, nullptr);
  ASSERT_NE(shutdownCount, nullptr);
  ASSERT_NE(resetShutdown, nullptr);
  reset();
  resetShutdown();

  const auto amd = sysfs.AddDevice(226, 128, "pci0000:00/0000:05:00.0", "0x1002", "amdgpu");
  FakeSysfs::AddValidMeasurements(amd);
  LinuxGpuTelemetryProvider router{sysfs.Root(), KODI_TEST_NVML_MOCK_LIBRARY};
  EXPECT_TRUE(
      router.Collect(Authority(GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128))));
  EXPECT_EQ(count(), 0U);

  auto now = NvidiaGpuTelemetryProvider::Clock::time_point{};
  ASSERT_EQ(setenv("KODI_TEST_NVML_INIT_FAILURE", "1", 1), 0);
  {
    NvidiaGpuTelemetryProvider provider{sysfs.Root(), KODI_TEST_NVML_MOCK_LIBRARY,
                                        [&now] { return now; }};
    EXPECT_FALSE(provider.Collect(authority));
    EXPECT_FALSE(provider.Collect(authority));
    EXPECT_EQ(count(), 1U);
    ASSERT_EQ(unsetenv("KODI_TEST_NVML_INIT_FAILURE"), 0);
    now += std::chrono::milliseconds(500);
    EXPECT_FALSE(provider.Collect(authority));
    EXPECT_EQ(count(), 1U);
    now += std::chrono::milliseconds(500);
    EXPECT_TRUE(provider.Collect(authority));
    EXPECT_EQ(count(), 2U);
  }
  EXPECT_EQ(shutdownCount(), 1U);
  dlclose(mock);
}
#endif

TEST(TestGpuTelemetryLinux, MalformedAndOverflowingAttributesAreUnavailableIndependently)
{
  FakeSysfs sysfs;
  const auto device = sysfs.AddDevice(226, 128, "pci0000:00/0000:03:00.0");
  FakeSysfs::AddValidMeasurements(device, "101", "18446744073709551616", "17179869184");
  const auto snapshot = AmdGpuTelemetryProvider{sysfs.Root()}.Collect(
      Authority(GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128)));
  ASSERT_TRUE(snapshot);
  EXPECT_EQ(snapshot->deviceGpuUtilisationPercent.state,
            GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
  EXPECT_EQ(snapshot->vramUsedBytes.state, GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
  EXPECT_EQ(snapshot->vramTotalBytes.state, GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
  EXPECT_TRUE(snapshot->temperatureCelsius.IsAvailable());
  EXPECT_TRUE(snapshot->powerWatts.IsAvailable());
}

TEST(TestGpuTelemetryLinux, MissingAttributesRemainUnsupportedAndVramZeroIsValid)
{
  FakeSysfs sysfs;
  const auto device = sysfs.AddDevice(226, 128, "pci0000:00/0000:03:00.0");
  FakeSysfs::AddValidMeasurements(device, "0", "0", "17179869184");
  const auto hwmon = device / "hwmon/hwmon8";
  std::filesystem::remove(hwmon / "freq2_label");
  std::filesystem::remove(hwmon / "freq2_input");
  const auto snapshot = AmdGpuTelemetryProvider{sysfs.Root()}.Collect(
      Authority(GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128)));
  ASSERT_TRUE(snapshot);
  ASSERT_TRUE(snapshot->deviceGpuUtilisationPercent.IsAvailable());
  EXPECT_DOUBLE_EQ(*snapshot->deviceGpuUtilisationPercent.value, 0.0);
  ASSERT_TRUE(snapshot->vramUsedBytes.IsAvailable());
  EXPECT_EQ(*snapshot->vramUsedBytes.value, 0U);
  EXPECT_EQ(snapshot->memoryClockHertz.state, GpuMeasurementState::UNSUPPORTED);
}

TEST(TestGpuTelemetryLinux, VramValidationAndAuthorityGenerationAreExact)
{
  FakeSysfs sysfs;
  const auto device = sysfs.AddDevice(226, 128, "pci0000:00/0000:03:00.0");
  FakeSysfs::AddValidMeasurements(device, "0", "20", "10");
  const auto contextId = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
  const auto oldAuthority = Authority(contextId, 12);
  auto snapshot = AmdGpuTelemetryProvider{sysfs.Root()}.Collect(oldAuthority);
  ASSERT_TRUE(snapshot);
  EXPECT_EQ(snapshot->deviceAuthorityGeneration, 12U);
  EXPECT_EQ(snapshot->vramUtilisationPercent.state, GpuMeasurementState::TEMPORARILY_UNAVAILABLE);

  GpuTelemetryStore store;
  const auto current = store.PublishDeviceAuthority(oldAuthority.executionContext, 7, 13);
  ASSERT_TRUE(current);
  EXPECT_FALSE(store.Publish(*snapshot));
}

TEST(TestGpuTelemetryLinux, NativeHardwareProbeWhenDrmNodeIsSpecified)
{
  const char* const nodePath = std::getenv("KODI_GPU_TELEMETRY_TEST_DRM_NODE");
  if (!nodePath || !*nodePath)
    GTEST_SKIP() << "Set KODI_GPU_TELEMETRY_TEST_DRM_NODE to an explicitly selected DRM node";

  uint32_t deviceMajor{};
  uint32_t deviceMinor{};
  struct stat nodeStat{};
  if (stat(nodePath, &nodeStat) == 0 && S_ISCHR(nodeStat.st_mode))
  {
    deviceMajor = static_cast<uint32_t>(major(nodeStat.st_rdev));
    deviceMinor = static_cast<uint32_t>(minor(nodeStat.st_rdev));
  }
  else
  {
    std::ifstream devFile(std::filesystem::path{nodePath} / "dev");
    std::string dev;
    ASSERT_TRUE(std::getline(devFile, dev)) << nodePath << " is not a DRM node or sysfs DRM entry";
    const auto separator = dev.find(':');
    ASSERT_NE(separator, std::string::npos);
    const auto [majorEnd, majorError] =
        std::from_chars(dev.data(), dev.data() + separator, deviceMajor);
    const auto [minorEnd, minorError] =
        std::from_chars(dev.data() + separator + 1, dev.data() + dev.size(), deviceMinor);
    ASSERT_EQ(majorError, std::errc{});
    ASSERT_EQ(minorError, std::errc{});
    ASSERT_EQ(majorEnd, dev.data() + separator);
    ASSERT_EQ(minorEnd, dev.data() + dev.size());
  }
  const auto physical =
      GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(deviceMajor, deviceMinor);
  ASSERT_TRUE(physical.IsValid());

  const auto authority = Authority(physical);
  const auto snapshot = AmdGpuTelemetryProvider{}.Collect(authority);
  ASSERT_TRUE(snapshot) << "The specified DRM node is not a currently resolvable AMD amdgpu device";
  ASSERT_EQ(snapshot->executionContext, authority.executionContext);
  ASSERT_EQ(snapshot->deviceAuthorityGeneration, authority.publicationGeneration);
  ASSERT_TRUE(snapshot->deviceGpuUtilisationPercent.IsAvailable());
  ASSERT_TRUE(snapshot->vramUsedBytes.IsAvailable());
  ASSERT_TRUE(snapshot->vramTotalBytes.IsAvailable());

  std::cout << "AMD sysfs probe for " << nodePath << " (" << deviceMajor << ':' << deviceMinor
            << "): gpu=" << *snapshot->deviceGpuUtilisationPercent.value
            << "% vram=" << *snapshot->vramUsedBytes.value << '/' << *snapshot->vramTotalBytes.value
            << " bytes temperature=";
  if (snapshot->temperatureCelsius.IsAvailable())
    std::cout << *snapshot->temperatureCelsius.value << " C";
  else
    std::cout << "unavailable";
  std::cout << " power=";
  if (snapshot->powerWatts.IsAvailable())
    std::cout << *snapshot->powerWatts.value << " W";
  else
    std::cout << "unavailable";
  std::cout << '\n';
}

TEST(TestGpuTelemetryLinux, ParsesFdinfoCountersUnitsAndCapacity)
{
  const auto parsed = ParseDrmClientFdInfo("pos: 0\n"
                                           "drm-driver: amdgpu\n"
                                           "drm-pdev: 0000:03:00.0\n"
                                           "drm-client-id: 61\n"
                                           "drm-engine-capacity-gfx: 2\n"
                                           "drm-engine-gfx: 123456789 ns\n"
                                           "drm-engine-enc: 0 ns\n");
  ASSERT_TRUE(parsed);
  EXPECT_EQ(parsed->driver, "amdgpu");
  EXPECT_EQ(parsed->pciAddress, "0000:03:00.0");
  EXPECT_EQ(parsed->clientId, 61U);
  ASSERT_TRUE(parsed->engines.contains("gfx"));
  EXPECT_EQ(parsed->engines.at("gfx").cumulativeNanoseconds, 123456789U);
  EXPECT_EQ(parsed->engines.at("gfx").capacity, 2U);
  EXPECT_TRUE(parsed->engines.at("enc").valid);
  EXPECT_EQ(parsed->engines.at("enc").cumulativeNanoseconds, 0U);

  const auto badUnit =
      ParseDrmClientFdInfo("drm-driver: amdgpu\ndrm-pdev: 0000:03:00.0\ndrm-client-id: 61\n"
                           "drm-engine-gfx: 4 us\n");
  ASSERT_TRUE(badUnit);
  EXPECT_FALSE(badUnit->engines.at("gfx").valid);
  EXPECT_FALSE(ParseDrmClientFdInfo("drm-driver: amdgpu\ndrm-pdev: 0000:03:00.0\n"));
}

TEST(TestGpuTelemetryLinux, ParsesXeCycleCountersSeparatelyFromNanoseconds)
{
  const auto parsed = ParseDrmClientFdInfo("drm-driver: xe\n"
                                           "drm-pdev: 0000:03:00.0\n"
                                           "drm-client-id: 12\n"
                                           "drm-engine-capacity-vcs: 2\n"
                                           "drm-cycles-vcs: 125\n"
                                           "drm-total-cycles-vcs: 1000\n");
  ASSERT_TRUE(parsed);
  const auto& counter = parsed->engines.at("vcs");
  EXPECT_TRUE(counter.valid);
  EXPECT_EQ(counter.unit, DrmEngineCounter::Unit::CYCLES);
  EXPECT_EQ(counter.cumulativeCycles, 125U);
  EXPECT_EQ(counter.totalCycles, 1000U);
  EXPECT_EQ(counter.capacity, 2U);

  const auto missingTotal = ParseDrmClientFdInfo(
      "drm-driver: xe\ndrm-pdev: 0000:03:00.0\ndrm-client-id: 12\ndrm-cycles-vcs: 0\n");
  ASSERT_TRUE(missingTotal);
  EXPECT_FALSE(missingTotal->engines.at("vcs").valid);
}

TEST(TestGpuTelemetryLinux, XeVideoActivityUsesBusyCyclesGpuTimestampAndCapacity)
{
  const auto physical = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 131);
  const auto authority = Authority(physical, 7);
  const auto start = GpuTelemetrySnapshot::Clock::time_point{} + std::chrono::seconds(9);
  auto client = [&](uint64_t busy, uint64_t total, uint32_t capacity = 2)
  {
    DrmEngineCounter counter;
    counter.unit = DrmEngineCounter::Unit::CYCLES;
    counter.cumulativeCycles = busy;
    counter.totalCycles = total;
    counter.capacity = capacity;
    QualifiedDrmClient result{"xe", "0000:03:00.0", physical, 24, {}};
    result.engines.emplace("vcs", counter);
    return result;
  };

  LinuxDrmClientAccounting accounting;
  auto result = accounting.Sample(authority, "xe", {client(100, 10'000)},
                                  AmdVideoEngineSemantics::UNKNOWN, start);
  EXPECT_FALSE(result.videoUtilisationPercent.IsAvailable());
  result = accounting.Sample(authority, "xe", {client(300, 12'000)},
                             AmdVideoEngineSemantics::UNKNOWN, start + std::chrono::seconds(3));
  ASSERT_TRUE(result.videoUtilisationPercent.IsAvailable());
  EXPECT_DOUBLE_EQ(*result.videoUtilisationPercent.value, 5.0);

  result = accounting.Sample(authority, "xe", {client(300, 14'000)},
                             AmdVideoEngineSemantics::UNKNOWN, start + std::chrono::seconds(4));
  ASSERT_TRUE(result.videoUtilisationPercent.IsAvailable());
  EXPECT_DOUBLE_EQ(*result.videoUtilisationPercent.value, 0.0);
  result = accounting.Sample(authority, "xe", {client(350, 16'000, 4)},
                             AmdVideoEngineSemantics::UNKNOWN, start + std::chrono::seconds(5));
  EXPECT_FALSE(result.videoUtilisationPercent.IsAvailable());
}

TEST(TestGpuTelemetryLinux, I915VideoEnhancementRemainsSeparateFromVideoEngine)
{
  const auto physical = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 131);
  const auto authority = Authority(physical, 8);
  const auto start = GpuTelemetrySnapshot::Clock::time_point{} + std::chrono::seconds(12);
  QualifiedDrmClient client{"i915", "0000:03:00.0", physical, 31, {}};
  client.engines.emplace("video", DrmEngineCounter{.cumulativeNanoseconds = 100, .capacity = 2});
  client.engines.emplace("video-enhance",
                         DrmEngineCounter{.cumulativeNanoseconds = 100, .capacity = 1});
  LinuxDrmClientAccounting accounting;
  static_cast<void>(
      accounting.Sample(authority, "i915", {client}, AmdVideoEngineSemantics::UNKNOWN, start));
  client.engines["video"].cumulativeNanoseconds = 50'000'100;
  client.engines["video-enhance"].cumulativeNanoseconds = 900'000'100;
  const auto result =
      accounting.Sample(authority, "i915", {client}, AmdVideoEngineSemantics::UNKNOWN,
                        start + std::chrono::seconds(1));
  ASSERT_TRUE(result.videoUtilisationPercent.IsAvailable());
  EXPECT_DOUBLE_EQ(*result.videoUtilisationPercent.value, 2.5);
}

TEST(TestGpuTelemetryLinux, ReadsOnlyQualifiedProcessFdinfoAndDeduplicatesSharedFds)
{
  FakeSysfs sysfs;
  const auto fdinfo = sysfs.Root() / "proc/self/fdinfo";
  const std::string first = "drm-driver: amdgpu\ndrm-pdev: 0000:03:00.0\ndrm-client-id: 5\n"
                            "drm-engine-gfx: 100 ns\n";
  const std::string duplicate = "drm-driver: amdgpu\ndrm-pdev: 0000:03:00.0\ndrm-client-id: 5\n"
                                "drm-engine-gfx: 120 ns\n";
  const std::string otherGpu = "drm-driver: amdgpu\ndrm-pdev: 0000:15:00.0\ndrm-client-id: 5\n"
                               "drm-engine-gfx: 900 ns\n";
  FakeSysfs::Write(fdinfo / "10", first);
  FakeSysfs::Write(fdinfo / "11", duplicate);
  FakeSysfs::Write(fdinfo / "12", otherGpu);
  FakeSysfs::Write(fdinfo / "not-a-fd", first);

  const auto identity = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
  LinuxDrmDevice device{identity, sysfs.Root() / "devices/pci0000:00/0000:03:00.0",
                        "amdgpu", 0x1002,
                        0x747e,   "0000:03:00.0"};
  const auto clients = ReadProcessDrmClients(device, fdinfo);
  ASSERT_EQ(clients.size(), 1U);
  EXPECT_EQ(clients.front().clientId, 5U);
  EXPECT_EQ(clients.front().engines.at("gfx").cumulativeNanoseconds, 120U);
}

TEST(TestGpuTelemetryLinux, DeduplicatesSharedDescriptorsAndQualifiesPhysicalDevice)
{
  const auto physical = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
  const auto parsed = DeduplicateDrmClients(
      {ClientFd("amdgpu", "0000:03:00.0", 41, 100), ClientFd("amdgpu", "0000:03:00.0", 41, 120),
       ClientFd("amdgpu", "0000:03:00.0", 42, 200), ClientFd("amdgpu", "0000:15:00.0", 41, 900),
       ClientFd("i915", "0000:03:00.0", 41, 900)},
      "amdgpu", "0000:03:00.0", physical);
  ASSERT_EQ(parsed.size(), 2U);
  EXPECT_EQ(parsed[0].clientId, 41U);
  EXPECT_EQ(parsed[0].engines.at("gfx").cumulativeNanoseconds, 120U);
  EXPECT_EQ(parsed[1].clientId, 42U);
  EXPECT_EQ(parsed[0].physicalDevice, physical);
}

TEST(TestGpuTelemetryLinux, ClassifiesOnlyQualifiedAmdVideoEngineGenerations)
{
  EXPECT_EQ(ClassifyAmdVideoEngine(0x747e), AmdVideoEngineSemantics::UNIFIED_ENCODE_CLASS_ENGINE);
  EXPECT_EQ(ClassifyAmdVideoEngine(0x7550), AmdVideoEngineSemantics::UNIFIED_ENCODE_CLASS_ENGINE);
  EXPECT_EQ(ClassifyAmdVideoEngine(0x67df), AmdVideoEngineSemantics::LEGACY_DECODE_ENGINE);
  EXPECT_EQ(ClassifyAmdVideoEngine(0xffff), AmdVideoEngineSemantics::UNKNOWN);
}

TEST(TestGpuTelemetryLinux, FirstCounterSampleAndSubsequentDeltaDistinguishZero)
{
  const auto physical = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
  const auto authority = Authority(physical);
  const auto start = GpuTelemetrySnapshot::Clock::time_point{} + std::chrono::seconds(2);
  LinuxDrmClientAccounting accounting;
  auto clients = std::vector{
      Qualify(ClientFd("amdgpu", "0000:03:00.0", 1, 500'000'000, 100'000'000, 200'000'000))};
  auto result = accounting.Sample(authority, "amdgpu", clients,
                                  AmdVideoEngineSemantics::LEGACY_DECODE_ENGINE, start);
  EXPECT_EQ(result.graphicsUtilisationPercent.state, GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
  EXPECT_EQ(result.videoUtilisationPercent.state, GpuMeasurementState::TEMPORARILY_UNAVAILABLE);

  clients[0].engines["gfx"].cumulativeNanoseconds = 650'000'000;
  clients[0].engines["dec"].cumulativeNanoseconds = 300'000'000;
  clients[0].engines["enc"].cumulativeNanoseconds = 900'000'000;
  result =
      accounting.Sample(authority, "amdgpu", clients, AmdVideoEngineSemantics::LEGACY_DECODE_ENGINE,
                        start + std::chrono::seconds(1));
  ASSERT_TRUE(result.graphicsUtilisationPercent.IsAvailable());
  ASSERT_TRUE(result.videoUtilisationPercent.IsAvailable());
  EXPECT_DOUBLE_EQ(*result.graphicsUtilisationPercent.value, 15.0);
  EXPECT_DOUBLE_EQ(*result.videoUtilisationPercent.value, 20.0);

  result =
      accounting.Sample(authority, "amdgpu", clients, AmdVideoEngineSemantics::LEGACY_DECODE_ENGINE,
                        start + std::chrono::seconds(2));
  ASSERT_TRUE(result.graphicsUtilisationPercent.IsAvailable());
  EXPECT_DOUBLE_EQ(*result.graphicsUtilisationPercent.value, 0.0);
}

TEST(TestGpuTelemetryLinux, AggregatesClientsAndNormalizesByCapacity)
{
  const auto physical = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
  const auto authority = Authority(physical);
  const auto start = GpuTelemetrySnapshot::Clock::time_point{} + std::chrono::seconds(3);
  LinuxDrmClientAccounting accounting;
  auto clients = std::vector{
      Qualify(ClientFd("amdgpu", "0000:03:00.0", 1, 100'000'000, std::nullopt, std::nullopt, 2)),
      Qualify(ClientFd("amdgpu", "0000:03:00.0", 2, 400'000'000, std::nullopt, std::nullopt, 2))};
  static_cast<void>(
      accounting.Sample(authority, "amdgpu", clients, AmdVideoEngineSemantics::UNKNOWN, start));
  clients[0].engines["gfx"].cumulativeNanoseconds = 200'000'000;
  clients[1].engines["gfx"].cumulativeNanoseconds = 600'000'000;
  const auto result =
      accounting.Sample(authority, "amdgpu", clients, AmdVideoEngineSemantics::UNKNOWN,
                        start + std::chrono::seconds(1));
  ASSERT_TRUE(result.graphicsUtilisationPercent.IsAvailable());
  EXPECT_DOUBLE_EQ(*result.graphicsUtilisationPercent.value, 15.0);
  EXPECT_EQ(result.videoUtilisationPercent.state, GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
}

TEST(TestGpuTelemetryLinux,
     CounterResetCapacityChangeClientReplacementAndAuthorityChangeResetBaseline)
{
  const auto physical = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
  auto authority = Authority(physical, 1);
  const auto start = GpuTelemetrySnapshot::Clock::time_point{} + std::chrono::seconds(4);
  LinuxDrmClientAccounting accounting;
  auto client = Qualify(ClientFd("amdgpu", "0000:03:00.0", 1, 500));
  auto result =
      accounting.Sample(authority, "amdgpu", {client}, AmdVideoEngineSemantics::UNKNOWN, start);
  EXPECT_FALSE(result.graphicsUtilisationPercent.IsAvailable());

  client.engines["gfx"].cumulativeNanoseconds = 400;
  result = accounting.Sample(authority, "amdgpu", {client}, AmdVideoEngineSemantics::UNKNOWN,
                             start + std::chrono::seconds(1));
  EXPECT_EQ(result.graphicsUtilisationPercent.state, GpuMeasurementState::TEMPORARILY_UNAVAILABLE);

  client.engines["gfx"] = {800, 2, true};
  result = accounting.Sample(authority, "amdgpu", {client}, AmdVideoEngineSemantics::UNKNOWN,
                             start + std::chrono::seconds(2));
  EXPECT_FALSE(result.graphicsUtilisationPercent.IsAvailable());
  client.engines["gfx"] = {900, 2, true};
  result = accounting.Sample(authority, "amdgpu", {client}, AmdVideoEngineSemantics::UNKNOWN,
                             start + std::chrono::seconds(3));
  ASSERT_TRUE(result.graphicsUtilisationPercent.IsAvailable());
  EXPECT_DOUBLE_EQ(*result.graphicsUtilisationPercent.value, 0.000005);

  auto replacement = Qualify(ClientFd("amdgpu", "0000:03:00.0", 2, 10));
  result = accounting.Sample(authority, "amdgpu", {replacement}, AmdVideoEngineSemantics::UNKNOWN,
                             start + std::chrono::seconds(4));
  EXPECT_FALSE(result.graphicsUtilisationPercent.IsAvailable());
  authority = Authority(physical, 2);
  result = accounting.Sample(authority, "amdgpu", {replacement}, AmdVideoEngineSemantics::UNKNOWN,
                             start + std::chrono::seconds(5));
  EXPECT_FALSE(result.graphicsUtilisationPercent.IsAvailable());
}

TEST(TestGpuTelemetryLinux, UnifiedVideoCounterUsesEncodeClassOnlyWhenQualified)
{
  const auto physical = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
  const auto authority = Authority(physical);
  const auto start = GpuTelemetrySnapshot::Clock::time_point{} + std::chrono::seconds(5);
  LinuxDrmClientAccounting accounting;
  auto client = Qualify(ClientFd("amdgpu", "0000:03:00.0", 1, 1, 5, 5));
  static_cast<void>(accounting.Sample(authority, "amdgpu", {client},
                                      AmdVideoEngineSemantics::UNIFIED_ENCODE_CLASS_ENGINE, start));
  client.engines["enc"].cumulativeNanoseconds = 500'000'005;
  const auto unified = accounting.Sample(authority, "amdgpu", {client},
                                         AmdVideoEngineSemantics::UNIFIED_ENCODE_CLASS_ENGINE,
                                         start + std::chrono::seconds(1));
  ASSERT_TRUE(unified.videoUtilisationPercent.IsAvailable());
  EXPECT_DOUBLE_EQ(*unified.videoUtilisationPercent.value, 50.0);

  LinuxDrmClientAccounting unknownAccounting;
  client.engines["enc"].cumulativeNanoseconds = 900;
  static_cast<void>(unknownAccounting.Sample(authority, "amdgpu", {client},
                                             AmdVideoEngineSemantics::UNKNOWN, start));
  client.engines["dec"].cumulativeNanoseconds = 400'000'005;
  const auto unknown =
      unknownAccounting.Sample(authority, "amdgpu", {client}, AmdVideoEngineSemantics::UNKNOWN,
                               start + std::chrono::seconds(1));
  ASSERT_TRUE(unknown.videoUtilisationPercent.IsAvailable());
  EXPECT_DOUBLE_EQ(*unknown.videoUtilisationPercent.value, 40.0);
}

TEST(TestGpuTelemetryLinux, DisappearingClientSetRemainsTemporarilyUnavailable)
{
  const auto physical = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
  const auto authority = Authority(physical);
  const auto at = GpuTelemetrySnapshot::Clock::time_point{} + std::chrono::seconds(6);
  LinuxDrmClientAccounting accounting;
  const auto result =
      accounting.Sample(authority, "amdgpu", {}, AmdVideoEngineSemantics::LEGACY_DECODE_ENGINE, at);
  EXPECT_EQ(result.graphicsUtilisationPercent.state, GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
  EXPECT_EQ(result.videoUtilisationPercent.state, GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
}

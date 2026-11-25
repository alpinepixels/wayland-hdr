/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "GpuTelemetry.h"

#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace KODI::UTILS
{

struct LinuxDrmDevice
{
  KODI::RENDERING::GraphicsPhysicalDeviceIdentity identity;
  std::filesystem::path sysfsDevice;
  std::string driver;
  uint32_t vendorId{};
  uint32_t deviceId{};
  std::string pciAddress;
};

/*! Resolves a DRM dev_t identity through /sys/dev/char to its physical device. */
class LinuxDrmDeviceResolver
{
public:
  explicit LinuxDrmDeviceResolver(std::filesystem::path sysfsRoot = "/sys")
    : m_sysfsRoot(std::move(sysfsRoot))
  {
  }

  [[nodiscard]] std::optional<LinuxDrmDevice> Resolve(
      KODI::RENDERING::GraphicsPhysicalDeviceIdentity identity) const;

private:
  std::filesystem::path m_sysfsRoot;
};

/*! Read-only AMD amdgpu sysfs collector for one committed renderer authority. */
class AmdGpuTelemetryProvider
{
public:
  explicit AmdGpuTelemetryProvider(std::filesystem::path sysfsRoot = "/sys")
    : m_resolver(std::move(sysfsRoot))
  {
  }

  [[nodiscard]] std::optional<GpuTelemetrySnapshot> Collect(
      const GpuTelemetryDeviceAuthority& authority) const;

private:
  LinuxDrmDeviceResolver m_resolver;
};

struct IntelPmuReading
{
  uint64_t value{};
  uint64_t timeEnabled{};
  uint64_t timeRunning{};
};

struct XePmuEngine
{
  uint32_t gt{};
  uint32_t engineClass{};
  uint32_t instance{};

  friend bool operator==(const XePmuEngine&, const XePmuEngine&) = default;
};

struct XePmuReading
{
  uint64_t activeTicks{};
  uint64_t totalTicks{};
  uint64_t timeEnabled{};
  uint64_t timeRunning{};
};

struct IntelPmuSyscalls
{
  std::function<int(uint32_t type, uint64_t config, int cpu)> open;
  std::function<bool(int fd, IntelPmuReading& reading)> read;
  std::function<void(int fd)> close;
  std::function<std::optional<std::vector<XePmuEngine>>(const LinuxDrmDevice&)> queryXeEngines;
  std::function<std::optional<std::pair<int, int>>(
      uint32_t type, uint64_t activeConfig, uint64_t totalConfig, int cpu)>
      openXeGroup;
  std::function<bool(int leaderFd, int memberFd, XePmuReading& reading)> readXeGroup;
  std::function<std::chrono::steady_clock::time_point()> now;
};

/*! Owns persistent system-wide per-engine Intel PMU descriptors for one device authority. */
class IntelPmuCollector
{
public:
  explicit IntelPmuCollector(std::filesystem::path sysfsRoot = "/sys",
                             IntelPmuSyscalls syscalls = {});
  ~IntelPmuCollector();
  IntelPmuCollector(const IntelPmuCollector&) = delete;
  IntelPmuCollector& operator=(const IntelPmuCollector&) = delete;

  [[nodiscard]] GpuMeasurement<double> Collect(const LinuxDrmDevice& device,
                                               const GpuTelemetryDeviceAuthority& authority,
                                               std::optional<uint64_t>* coverageIdentity = nullptr);
  void Reset() noexcept;

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

/*! Intel i915/xe collector. System-wide utilization is the busiest engine's busy-time percentage;
 * Kodi-specific activity remains separately sourced from DRM fdinfo. */
class IntelGpuTelemetryProvider
{
public:
  explicit IntelGpuTelemetryProvider(std::filesystem::path sysfsRoot = "/sys",
                                     IntelPmuSyscalls syscalls = {});

  [[nodiscard]] std::optional<GpuTelemetrySnapshot> Collect(
      const GpuTelemetryDeviceAuthority& authority) const;
  void Reset() noexcept;

private:
  LinuxDrmDeviceResolver m_resolver;
  mutable std::mutex m_energyMutex;
  mutable std::optional<
      std::tuple<GpuTelemetryDeviceAuthority, uint64_t, GpuTelemetrySnapshot::Clock::time_point>>
      m_energyBaseline;
  mutable IntelPmuCollector m_pmu;
};

[[nodiscard]] GpuMeasurement<double> IntelPowerFromEnergyDelta(
    uint64_t deltaMicrojoules, std::chrono::nanoseconds elapsed) noexcept;

/*! NVIDIA NVML provider. The optional path is exposed for deterministic ABI simulation tests. */
class NvidiaGpuTelemetryProvider
{
public:
  using Clock = std::chrono::steady_clock;
  using Now = std::function<Clock::time_point()>;

  explicit NvidiaGpuTelemetryProvider(
      std::filesystem::path sysfsRoot = "/sys",
      std::string libraryPath = "libnvidia-ml.so.1",
      Now now = [] { return Clock::now(); });
  ~NvidiaGpuTelemetryProvider();
  NvidiaGpuTelemetryProvider(const NvidiaGpuTelemetryProvider&) = delete;
  NvidiaGpuTelemetryProvider& operator=(const NvidiaGpuTelemetryProvider&) = delete;

  [[nodiscard]] std::optional<GpuTelemetrySnapshot> Collect(
      const GpuTelemetryDeviceAuthority& authority);
  void Reset() noexcept;
  void ResetProcessBaseline() noexcept;

private:
  struct Impl;
  LinuxDrmDeviceResolver m_resolver;
  std::unique_ptr<Impl> m_impl;
};

/*! Selects a provider only from the exact committed device's PCI vendor and bound driver. */
class LinuxGpuTelemetryProvider
{
public:
  explicit LinuxGpuTelemetryProvider(std::filesystem::path sysfsRoot = "/sys",
                                     std::string nvmlLibrary = "libnvidia-ml.so.1");
  [[nodiscard]] std::optional<GpuTelemetrySnapshot> Collect(
      const GpuTelemetryDeviceAuthority& authority);
  void Reset() noexcept;
  void ResetProcessBaseline() noexcept;

private:
  LinuxDrmDeviceResolver m_resolver;
  AmdGpuTelemetryProvider m_amd;
  IntelGpuTelemetryProvider m_intel;
  NvidiaGpuTelemetryProvider m_nvidia;
};

struct DrmEngineCounter
{
  uint64_t cumulativeNanoseconds{};
  uint32_t capacity{1};
  bool valid{true};
  uint64_t cumulativeCycles{};
  uint64_t totalCycles{};
  enum class Unit : uint8_t
  {
    NANOSECONDS,
    CYCLES,
  } unit{Unit::NANOSECONDS};
};

struct DrmClientFdInfo
{
  std::string driver;
  std::string pciAddress;
  uint64_t clientId{};
  std::map<std::string, DrmEngineCounter, std::less<>> engines;
};

struct QualifiedDrmClient
{
  std::string driver;
  std::string pciAddress;
  KODI::RENDERING::GraphicsPhysicalDeviceIdentity physicalDevice;
  uint64_t clientId{};
  std::map<std::string, DrmEngineCounter, std::less<>> engines;

  friend bool operator==(const QualifiedDrmClient&, const QualifiedDrmClient&) = default;
};

[[nodiscard]] std::optional<DrmClientFdInfo> ParseDrmClientFdInfo(std::string_view text);

[[nodiscard]] std::vector<QualifiedDrmClient> DeduplicateDrmClients(
    const std::vector<DrmClientFdInfo>& descriptors,
    std::string_view expectedDriver,
    std::string_view expectedPciAddress,
    KODI::RENDERING::GraphicsPhysicalDeviceIdentity expectedPhysicalDevice);

[[nodiscard]] std::vector<QualifiedDrmClient> ReadProcessDrmClients(
    const LinuxDrmDevice& device, std::filesystem::path fdinfoDirectory = "/proc/self/fdinfo");

enum class AmdVideoEngineSemantics : uint8_t
{
  UNKNOWN,
  LEGACY_DECODE_ENGINE,
  UNIFIED_ENCODE_CLASS_ENGINE,
};

[[nodiscard]] AmdVideoEngineSemantics ClassifyAmdVideoEngine(uint32_t pciDeviceId) noexcept;

struct GpuEngineActivity
{
  GpuMeasurement<double> graphicsUtilisationPercent{GpuMeasurement<double>::Unsupported()};
  GpuMeasurement<double> videoUtilisationPercent{GpuMeasurement<double>::Unsupported()};
};

/*! Delta accounting shared by Linux DRM providers; engine names are supplied by a qualified profile. */
class LinuxDrmClientAccounting
{
public:
  [[nodiscard]] GpuEngineActivity Sample(const GpuTelemetryDeviceAuthority& authority,
                                         std::string_view expectedDriver,
                                         const std::vector<QualifiedDrmClient>& clients,
                                         AmdVideoEngineSemantics videoSemantics,
                                         GpuTelemetrySnapshot::Clock::time_point sampledAt);

  void Reset() noexcept;

private:
  struct ClientKey
  {
    std::string driver;
    KODI::RENDERING::GraphicsPhysicalDeviceIdentity physicalDevice;
    uint64_t clientId{};

    friend bool operator<(const ClientKey& a, const ClientKey& b)
    {
      if (a.driver != b.driver)
        return a.driver < b.driver;
      if (a.physicalDevice.value != b.physicalDevice.value)
        return a.physicalDevice.value < b.physicalDevice.value;
      return a.clientId < b.clientId;
    }
  };

  std::optional<GpuTelemetryDeviceAuthority> m_authority;
  std::optional<GpuTelemetrySnapshot::Clock::time_point> m_previousSampleAt;
  std::map<ClientKey, QualifiedDrmClient> m_previousClients;
};

} // namespace KODI::UTILS

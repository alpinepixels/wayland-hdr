/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "GpuTelemetry.h"

#include <filesystem>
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

/*! Intel i915/xe sysfs collector. Device-wide busy is reported only when the driver exposes
 * gpu_busy_percent; per-process engine accounting is supplied separately from DRM fdinfo. */
class IntelGpuTelemetryProvider
{
public:
  explicit IntelGpuTelemetryProvider(std::filesystem::path sysfsRoot = "/sys")
    : m_resolver(std::move(sysfsRoot))
  {
  }

  [[nodiscard]] std::optional<GpuTelemetrySnapshot> Collect(
      const GpuTelemetryDeviceAuthority& authority) const;

private:
  LinuxDrmDeviceResolver m_resolver;
  mutable std::mutex m_energyMutex;
  mutable std::optional<
      std::tuple<GpuTelemetryDeviceAuthority, uint64_t, GpuTelemetrySnapshot::Clock::time_point>>
      m_energyBaseline;
};

[[nodiscard]] GpuMeasurement<double> IntelPowerFromEnergyDelta(
    uint64_t deltaMicrojoules, std::chrono::nanoseconds elapsed) noexcept;

/*! NVIDIA NVML provider. The optional path is exposed for deterministic ABI simulation tests. */
class NvidiaGpuTelemetryProvider
{
public:
  explicit NvidiaGpuTelemetryProvider(std::filesystem::path sysfsRoot = "/sys",
                                      std::string libraryPath = "libnvidia-ml.so.1");
  ~NvidiaGpuTelemetryProvider();
  NvidiaGpuTelemetryProvider(const NvidiaGpuTelemetryProvider&) = delete;
  NvidiaGpuTelemetryProvider& operator=(const NvidiaGpuTelemetryProvider&) = delete;

  [[nodiscard]] std::optional<GpuTelemetrySnapshot> Collect(
      const GpuTelemetryDeviceAuthority& authority);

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

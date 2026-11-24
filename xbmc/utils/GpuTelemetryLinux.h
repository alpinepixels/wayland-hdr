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
#include <optional>
#include <string>
#include <string_view>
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

struct DrmEngineCounter
{
  uint64_t cumulativeNanoseconds{};
  uint32_t capacity{1};
  bool valid{true};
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
    const LinuxDrmDevice& device,
    std::filesystem::path fdinfoDirectory = "/proc/self/fdinfo");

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
  [[nodiscard]] GpuEngineActivity Sample(
      const GpuTelemetryDeviceAuthority& authority,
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

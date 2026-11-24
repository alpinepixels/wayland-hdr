/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GpuTelemetryLinux.h"

#include "utils/StringUtils.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <system_error>
#include <tuple>
#include <vector>

#include <dlfcn.h>
#include <unistd.h>

namespace KODI::UTILS
{
namespace
{
enum class AttributeStatus
{
  AVAILABLE,
  UNSUPPORTED,
  TEMPORARILY_UNAVAILABLE,
};

struct Attribute
{
  AttributeStatus status{AttributeStatus::UNSUPPORTED};
  std::string value;
};

bool IsMissing(const std::error_code& error) noexcept
{
  return error == std::errc::no_such_file_or_directory || error == std::errc::not_a_directory;
}

Attribute ReadAttribute(const std::filesystem::path& path)
{
  std::error_code error;
  const bool exists = std::filesystem::exists(path, error);
  if (!exists && !error)
    return {};
  if (error)
    return {AttributeStatus::TEMPORARILY_UNAVAILABLE, {}};

  std::ifstream input(path);
  if (!input)
    return {AttributeStatus::TEMPORARILY_UNAVAILABLE, {}};

  std::string value;
  if (!std::getline(input, value))
    return {AttributeStatus::TEMPORARILY_UNAVAILABLE, {}};
  value = StringUtils::Trim(value);
  if (value.empty())
    return {AttributeStatus::TEMPORARILY_UNAVAILABLE, {}};
  return {AttributeStatus::AVAILABLE, std::move(value)};
}

template<typename T>
GpuMeasurement<T> Missing(const Attribute& attribute)
{
  return attribute.status == AttributeStatus::UNSUPPORTED
             ? GpuMeasurement<T>::Unsupported()
             : GpuMeasurement<T>::TemporarilyUnavailable();
}

std::optional<uint64_t> ParseUnsigned(std::string_view text, int base = 10)
{
  if (text.empty() || text.front() == '-' || text.front() == '+')
    return std::nullopt;
  uint64_t value{};
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, base);
  if (error != std::errc{} || end != text.data() + text.size())
    return std::nullopt;
  return value;
}

std::optional<int64_t> ParseSigned(std::string_view text)
{
  if (text.empty() || text.front() == '+')
    return std::nullopt;
  int64_t value{};
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (error != std::errc{} || end != text.data() + text.size())
    return std::nullopt;
  return value;
}

GpuMeasurement<double> Percent(const Attribute& attribute)
{
  if (attribute.status != AttributeStatus::AVAILABLE)
    return Missing<double>(attribute);
  const auto value = ParseUnsigned(attribute.value);
  if (!value || *value > 100)
    return GpuMeasurement<double>::TemporarilyUnavailable();
  return GpuMeasurement<double>::Available(static_cast<double>(*value));
}

GpuMeasurement<uint64_t> Bytes(const Attribute& attribute)
{
  if (attribute.status != AttributeStatus::AVAILABLE)
    return Missing<uint64_t>(attribute);
  const auto value = ParseUnsigned(attribute.value);
  if (!value)
    return GpuMeasurement<uint64_t>::TemporarilyUnavailable();
  return GpuMeasurement<uint64_t>::Available(*value);
}

GpuMeasurement<uint64_t> HexId(const std::filesystem::path& path)
{
  const auto attribute = ReadAttribute(path);
  if (attribute.status != AttributeStatus::AVAILABLE)
    return Missing<uint64_t>(attribute);
  const std::string_view value = attribute.value.starts_with("0x")
                                     ? std::string_view{attribute.value}.substr(2)
                                     : std::string_view{attribute.value};
  const auto parsed = ParseUnsigned(value, 16);
  return parsed ? GpuMeasurement<uint64_t>::Available(*parsed)
                : GpuMeasurement<uint64_t>::TemporarilyUnavailable();
}

std::string Lower(std::string value)
{
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

GpuMeasurement<double> Temperature(const std::filesystem::path& path)
{
  const auto attribute = ReadAttribute(path);
  if (attribute.status != AttributeStatus::AVAILABLE)
    return Missing<double>(attribute);
  const auto milliCelsius = ParseSigned(attribute.value);
  if (!milliCelsius || *milliCelsius < -40000 || *milliCelsius > 200000)
    return GpuMeasurement<double>::TemporarilyUnavailable();
  return GpuMeasurement<double>::Available(static_cast<double>(*milliCelsius) / 1000.0);
}

GpuMeasurement<double> Power(const std::filesystem::path& path)
{
  const auto attribute = ReadAttribute(path);
  if (attribute.status != AttributeStatus::AVAILABLE)
    return Missing<double>(attribute);
  const auto microwatts = ParseUnsigned(attribute.value);
  if (!microwatts || *microwatts > 2'000'000'000ULL)
    return GpuMeasurement<double>::TemporarilyUnavailable();
  return GpuMeasurement<double>::Available(static_cast<double>(*microwatts) / 1'000'000.0);
}

GpuMeasurement<uint64_t> Frequency(const std::filesystem::path& path)
{
  const auto attribute = ReadAttribute(path);
  if (attribute.status != AttributeStatus::AVAILABLE)
    return Missing<uint64_t>(attribute);
  const auto hertz = ParseUnsigned(attribute.value);
  if (!hertz || *hertz > 10'000'000'000ULL)
    return GpuMeasurement<uint64_t>::TemporarilyUnavailable();
  return GpuMeasurement<uint64_t>::Available(*hertz);
}

GpuMeasurement<uint64_t> FrequencyMHz(const std::filesystem::path& path)
{
  const auto attribute = ReadAttribute(path);
  if (attribute.status != AttributeStatus::AVAILABLE)
    return Missing<uint64_t>(attribute);
  const auto megahertz = ParseUnsigned(attribute.value);
  if (!megahertz || *megahertz > 10'000'000ULL)
    return GpuMeasurement<uint64_t>::TemporarilyUnavailable();
  return GpuMeasurement<uint64_t>::Available(*megahertz * 1'000'000ULL);
}

GpuMeasurement<uint64_t> IntelGraphicsFrequency(const std::filesystem::path& device,
                                                std::string_view driver)
{
  std::vector<uint64_t> values;
  bool unreadable = false;
  bool missing = false;
  std::error_code error;
  const auto readOne = [&](const std::filesystem::path& path)
  {
    const auto value = FrequencyMHz(path);
    if (value.IsAvailable())
      values.push_back(*value.value);
    else
    {
      unreadable |= value.state == GpuMeasurementState::TEMPORARILY_UNAVAILABLE;
      missing |= value.state == GpuMeasurementState::UNSUPPORTED;
    }
  };

  if (driver == "i915")
  {
    const auto gtRoot = device / "gt";
    std::filesystem::directory_iterator it(gtRoot, error), end;
    for (; !error && it != end; it.increment(error))
    {
      const auto name = it->path().filename().string();
      if (name.starts_with("gt") && it->is_directory(error) && !error)
        readOne(it->path() / "rps_act_freq_mhz");
    }
  }
  else
  {
    const auto sysfsDirectories = [&](const std::filesystem::path& parent, std::string_view prefix)
    {
      std::vector<std::filesystem::path> directories;
      std::error_code directoryError;
      std::filesystem::directory_iterator it(parent, directoryError), end;
      for (; !directoryError && it != end; it.increment(directoryError))
      {
        const auto name = it->path().filename().string();
        if (name.starts_with(prefix) && it->is_directory(directoryError) && !directoryError)
          directories.emplace_back(it->path());
      }
      if (directoryError && !IsMissing(directoryError))
        unreadable = true;
      return directories;
    };
    const auto tiles = sysfsDirectories(device, "tile");
    for (const auto& tile : tiles)
    {
      const auto gts = sysfsDirectories(tile, "gt");
      if (gts.empty())
        unreadable = true;
      for (const auto& gt : gts)
        readOne(gt / "freq0/act_freq");
    }
  }

  if (values.empty())
    return unreadable || (error && !IsMissing(error))
               ? GpuMeasurement<uint64_t>::TemporarilyUnavailable()
               : GpuMeasurement<uint64_t>::Unsupported();
  if (unreadable || missing || !std::all_of(values.begin(), values.end(),
                                 [&values](uint64_t value) { return value == values.front(); }))
    return GpuMeasurement<uint64_t>::TemporarilyUnavailable();
  return GpuMeasurement<uint64_t>::Available(values.front());
}

GpuMeasurement<double> IntelTemperature(const std::filesystem::path& device,
                                        std::string_view driver)
{
  const auto hwmon = device / "hwmon";
  bool found = false;
  bool unreadable = false;
  std::error_code error;
  std::filesystem::directory_iterator it(hwmon, error), end;
  for (; !error && it != end; it.increment(error))
  {
    if (!it->is_directory(error) || error)
      continue;
    const auto name = ReadAttribute(it->path() / "name");
    if (name.status != AttributeStatus::AVAILABLE || Lower(name.value) != driver)
      continue;
    if (driver == "i915")
    {
      // The documented i915 ABI defines temp1_input as GPU package temperature.
      const auto sensor = ReadAttribute(it->path() / "temp1_input");
      auto measurement = Temperature(it->path() / "temp1_input");
      if (measurement.IsAvailable())
        return measurement;
      found |= sensor.status == AttributeStatus::AVAILABLE;
      unreadable |= sensor.status == AttributeStatus::TEMPORARILY_UNAVAILABLE ||
                    measurement.state == GpuMeasurementState::TEMPORARILY_UNAVAILABLE;
      continue;
    }

    std::error_code channelError;
    std::filesystem::directory_iterator channel(it->path(), channelError), channelEnd;
    for (; !channelError && channel != channelEnd; channel.increment(channelError))
    {
      const auto filename = channel->path().filename().string();
      if (!filename.starts_with("temp") || !filename.ends_with("_label"))
        continue;
      const auto label = ReadAttribute(channel->path());
      const auto normalized = Lower(label.value);
      if (label.status != AttributeStatus::AVAILABLE ||
          (normalized != "gpu package" && normalized != "package" && normalized != "gpu"))
        continue;
      found = true;
      const auto stem = filename.substr(0, filename.size() - std::string{"_label"}.size());
      const auto inputPath = it->path() / (stem + "_input");
      const auto sensor = ReadAttribute(inputPath);
      auto measurement = Temperature(inputPath);
      if (measurement.IsAvailable())
        return measurement;
      found |= sensor.status == AttributeStatus::AVAILABLE;
      unreadable |= sensor.status == AttributeStatus::TEMPORARILY_UNAVAILABLE ||
                    measurement.state == GpuMeasurementState::TEMPORARILY_UNAVAILABLE;
    }
  }
  return found || unreadable || (error && !IsMissing(error))
             ? GpuMeasurement<double>::TemporarilyUnavailable()
             : GpuMeasurement<double>::Unsupported();
}

GpuMeasurement<uint64_t> IntelEnergy(const std::filesystem::path& device, std::string_view driver)
{
  bool unreadable = false;
  const auto hwmon = device / "hwmon";
  std::error_code error;
  std::filesystem::directory_iterator it(hwmon, error), end;
  for (; !error && it != end; it.increment(error))
  {
    if (!it->is_directory(error) || error)
      continue;
    const auto name = ReadAttribute(it->path() / "name");
    if (name.status != AttributeStatus::AVAILABLE || Lower(name.value) != driver)
      continue;
    const auto attribute = ReadAttribute(it->path() / "energy1_input");
    const auto value = Bytes(attribute);
    if (value.IsAvailable())
      return value;
    unreadable |= attribute.status == AttributeStatus::TEMPORARILY_UNAVAILABLE;
  }
  if (unreadable || (error && !IsMissing(error)))
    return GpuMeasurement<uint64_t>::TemporarilyUnavailable();
  return GpuMeasurement<uint64_t>::Unsupported();
}

GpuMeasurement<std::string> DeviceName(const std::filesystem::path& device);

GpuMeasurement<std::string> IntelDeviceName(const std::filesystem::path& device)
{
  // Several kernels expose a firmware product name; PCI IDs alone are not a model name.
  return DeviceName(device);
}

struct HwmonChannel
{
  std::filesystem::path directory;
  std::string name;
};

std::vector<HwmonChannel> HwmonChannels(const std::filesystem::path& device)
{
  std::vector<HwmonChannel> channels;
  std::error_code error;
  const auto hwmon = device / "hwmon";
  std::filesystem::directory_iterator it(hwmon, error), end;
  for (; !error && it != end; it.increment(error))
  {
    if (!it->is_directory(error) || error)
      continue;
    const auto name = ReadAttribute(it->path() / "name");
    if (name.status == AttributeStatus::AVAILABLE && Lower(name.value) == "amdgpu")
      channels.push_back({it->path(), name.value});
  }
  std::sort(channels.begin(), channels.end(), [](const auto& a, const auto& b)
            { return a.directory.native() < b.directory.native(); });
  return channels;
}

GpuMeasurement<double> FindTemperature(const std::filesystem::path& device)
{
  bool foundSensor = false;
  bool unreadable = false;
  for (const auto& channel : HwmonChannels(device))
  {
    std::error_code error;
    std::filesystem::directory_iterator it(channel.directory, error), end;
    for (; !error && it != end; it.increment(error))
    {
      const auto filename = it->path().filename().string();
      if (!filename.starts_with("temp") || !filename.ends_with("_label"))
        continue;
      const auto label = ReadAttribute(it->path());
      const auto normalized = Lower(label.value);
      if (label.status != AttributeStatus::AVAILABLE ||
          (normalized != "edge" && normalized != "gpu edge"))
        continue;
      foundSensor = true;
      auto input = filename.substr(0, filename.size() - std::string{"_label"}.size()) + "_input";
      auto value = Temperature(channel.directory / input);
      if (value.IsAvailable())
        return value;
      unreadable = true;
    }
  }
  if (foundSensor || unreadable)
    return GpuMeasurement<double>::TemporarilyUnavailable();
  return GpuMeasurement<double>::Unsupported();
}

GpuMeasurement<double> FindPower(const std::filesystem::path& device)
{
  bool sawQualifiedSensor = false;
  bool unreadable = false;
  for (const auto& channel : HwmonChannels(device))
  {
    std::error_code error;
    std::filesystem::directory_iterator it(channel.directory, error), end;
    for (; !error && it != end; it.increment(error))
    {
      const auto filename = it->path().filename().string();
      if (!filename.starts_with("power") || !filename.ends_with("_label"))
        continue;
      const auto label = ReadAttribute(it->path());
      if (label.status != AttributeStatus::AVAILABLE || Lower(label.value) != "ppt")
        continue;
      sawQualifiedSensor = true;
      const auto stem = filename.substr(0, filename.size() - std::string{"_label"}.size());
      auto value = Power(channel.directory / (stem + "_average"));
      if (!value.IsAvailable())
        value = Power(channel.directory / (stem + "_input"));
      if (value.IsAvailable())
        return value;
      unreadable = true;
    }
  }
  if (sawQualifiedSensor || unreadable)
    return GpuMeasurement<double>::TemporarilyUnavailable();
  return GpuMeasurement<double>::Unsupported();
}

GpuMeasurement<uint64_t> FindFrequency(const std::filesystem::path& device,
                                       std::string_view desiredLabel)
{
  bool sawLabel = false;
  for (const auto& channel : HwmonChannels(device))
  {
    std::error_code error;
    std::filesystem::directory_iterator it(channel.directory, error), end;
    for (; !error && it != end; it.increment(error))
    {
      const auto filename = it->path().filename().string();
      if (!filename.starts_with("freq") || !filename.ends_with("_label"))
        continue;
      const auto label = ReadAttribute(it->path());
      if (label.status != AttributeStatus::AVAILABLE || Lower(label.value) != desiredLabel)
        continue;
      sawLabel = true;
      const auto stem = filename.substr(0, filename.size() - std::string{"_label"}.size());
      return Frequency(channel.directory / (stem + "_input"));
    }
  }
  return sawLabel ? GpuMeasurement<uint64_t>::TemporarilyUnavailable()
                  : GpuMeasurement<uint64_t>::Unsupported();
}

GpuMeasurement<std::string> DeviceName(const std::filesystem::path& device)
{
  const auto attribute = ReadAttribute(device / "product_name");
  if (attribute.status != AttributeStatus::AVAILABLE)
    return Missing<std::string>(attribute);
  if (attribute.value.size() > 256 ||
      std::any_of(attribute.value.begin(), attribute.value.end(),
                  [](unsigned char c) { return c < 0x20 || c == 0x7f; }))
  {
    return GpuMeasurement<std::string>::TemporarilyUnavailable();
  }
  return GpuMeasurement<std::string>::Available(attribute.value);
}

} // namespace

std::optional<LinuxDrmDevice> LinuxDrmDeviceResolver::Resolve(
    KODI::RENDERING::GraphicsPhysicalDeviceIdentity identity) const
{
  if (!identity.IsValid())
    return std::nullopt;
  const uint64_t encodedMajor = identity.value >> 32U;
  const uint64_t encodedMinor = identity.value & 0xffffffffULL;
  if (encodedMajor == 0 || encodedMinor == 0 || encodedMajor - 1 > UINT32_MAX ||
      encodedMinor - 1 > UINT32_MAX)
    return std::nullopt;

  const auto major = static_cast<uint32_t>(encodedMajor - 1);
  const auto minor = static_cast<uint32_t>(encodedMinor - 1);
  std::error_code error;
  const auto node =
      m_sysfsRoot / "dev/char" / (std::to_string(major) + ":" + std::to_string(minor));
  const auto target = std::filesystem::canonical(node / "device", error);
  if (error || !std::filesystem::is_directory(target, error) || error)
    return std::nullopt;

  const auto vendor = HexId(target / "vendor");
  const auto device = HexId(target / "device");
  if (!vendor.IsAvailable() || !device.IsAvailable() ||
      *vendor.value > std::numeric_limits<uint32_t>::max() ||
      *device.value > std::numeric_limits<uint32_t>::max())
    return std::nullopt;

  const auto driverLink = target / "driver";
  const auto driverPath = std::filesystem::canonical(driverLink, error);
  if (error)
    return std::nullopt;
  const auto sysfsPath = target.native();
  const auto sysfsRoot = std::filesystem::canonical(m_sysfsRoot / "devices", error);
  if (error)
    return std::nullopt;
  const auto relativePath = target.lexically_relative(sysfsRoot);
  if (relativePath.empty() || *relativePath.begin() == "..")
    return std::nullopt;

  return LinuxDrmDevice{KODI::RENDERING::GraphicsPhysicalDeviceIdentity{identity.value},
                        target,
                        driverPath.filename().string(),
                        static_cast<uint32_t>(*vendor.value),
                        static_cast<uint32_t>(*device.value),
                        target.filename().string()};
}

std::optional<GpuTelemetrySnapshot> AmdGpuTelemetryProvider::Collect(
    const GpuTelemetryDeviceAuthority& authority) const
{
  if (!authority.IsValid())
    return std::nullopt;
  const auto device = m_resolver.Resolve(authority.executionContext.physicalDevice);
  if (!device || device->vendorId != 0x1002 || device->driver != "amdgpu")
    return std::nullopt;

  GpuTelemetrySnapshot snapshot;
  snapshot.executionContext = authority.executionContext;
  snapshot.deviceAuthorityGeneration = authority.publicationGeneration;
  snapshot.sampledAt = GpuTelemetrySnapshot::Clock::now();
  snapshot.deviceName = DeviceName(device->sysfsDevice);
  snapshot.deviceGpuUtilisationPercent =
      Percent(ReadAttribute(device->sysfsDevice / "gpu_busy_percent"));

  const auto used = Bytes(ReadAttribute(device->sysfsDevice / "mem_info_vram_used"));
  const auto total = Bytes(ReadAttribute(device->sysfsDevice / "mem_info_vram_total"));
  if (used.IsAvailable() && total.IsAvailable() && *total.value != 0 && *used.value <= *total.value)
  {
    snapshot.vramUsedBytes = used;
    snapshot.vramTotalBytes = total;
    snapshot.vramUtilisationPercent = GpuMeasurement<double>::Available(
        static_cast<double>(*used.value) * 100.0 / static_cast<double>(*total.value));
  }
  else
  {
    const auto invalid = used.state == GpuMeasurementState::UNSUPPORTED ||
                                 total.state == GpuMeasurementState::UNSUPPORTED
                             ? GpuMeasurementState::UNSUPPORTED
                             : GpuMeasurementState::TEMPORARILY_UNAVAILABLE;
    snapshot.vramUsedBytes = invalid == GpuMeasurementState::UNSUPPORTED
                                 ? GpuMeasurement<uint64_t>::Unsupported()
                                 : GpuMeasurement<uint64_t>::TemporarilyUnavailable();
    snapshot.vramTotalBytes = snapshot.vramUsedBytes;
    snapshot.vramUtilisationPercent = invalid == GpuMeasurementState::UNSUPPORTED
                                          ? GpuMeasurement<double>::Unsupported()
                                          : GpuMeasurement<double>::TemporarilyUnavailable();
  }

  snapshot.temperatureCelsius = FindTemperature(device->sysfsDevice);
  snapshot.powerWatts = FindPower(device->sysfsDevice);
  snapshot.graphicsClockHertz = FindFrequency(device->sysfsDevice, "sclk");
  snapshot.memoryClockHertz = FindFrequency(device->sysfsDevice, "mclk");
  return snapshot;
}

std::optional<GpuTelemetrySnapshot> IntelGpuTelemetryProvider::Collect(
    const GpuTelemetryDeviceAuthority& authority) const
{
  if (!authority.IsValid())
    return std::nullopt;
  const auto device = m_resolver.Resolve(authority.executionContext.physicalDevice);
  if (!device || device->vendorId != 0x8086 || (device->driver != "i915" && device->driver != "xe"))
    return std::nullopt;

  GpuTelemetrySnapshot snapshot;
  snapshot.executionContext = authority.executionContext;
  snapshot.deviceAuthorityGeneration = authority.publicationGeneration;
  snapshot.sampledAt = GpuTelemetrySnapshot::Clock::now();
  snapshot.deviceName = IntelDeviceName(device->sysfsDevice);
  snapshot.deviceGpuUtilisationPercent =
      Percent(ReadAttribute(device->sysfsDevice / "gpu_busy_percent"));

  const auto used = Bytes(ReadAttribute(device->sysfsDevice / "mem_info_vram_used"));
  const auto total = Bytes(ReadAttribute(device->sysfsDevice / "mem_info_vram_total"));
  snapshot.vramUsedBytes = used;
  snapshot.vramTotalBytes = total;
  if (used.IsAvailable() && total.IsAvailable() && *total.value != 0 && *used.value <= *total.value)
  {
    snapshot.vramUtilisationPercent = GpuMeasurement<double>::Available(
        static_cast<double>(*used.value) * 100.0 / static_cast<double>(*total.value));
  }
  else if (used.state == GpuMeasurementState::UNSUPPORTED ||
           total.state == GpuMeasurementState::UNSUPPORTED)
  {
    snapshot.vramUtilisationPercent = GpuMeasurement<double>::Unsupported();
  }
  else
  {
    snapshot.vramUtilisationPercent = GpuMeasurement<double>::TemporarilyUnavailable();
  }

  snapshot.temperatureCelsius = IntelTemperature(device->sysfsDevice, device->driver);
  const auto energy = IntelEnergy(device->sysfsDevice, device->driver);
  if (!energy.IsAvailable())
  {
    snapshot.powerWatts = energy.state == GpuMeasurementState::UNSUPPORTED
                              ? GpuMeasurement<double>::Unsupported()
                              : GpuMeasurement<double>::TemporarilyUnavailable();
    std::lock_guard lock{m_energyMutex};
    m_energyBaseline.reset();
  }
  else
  {
    std::lock_guard lock{m_energyMutex};
    if (m_energyBaseline)
    {
      const auto [previousAuthority, previousEnergy, previousAt] = *m_energyBaseline;
      if (previousAuthority == authority && *energy.value >= previousEnergy &&
          snapshot.sampledAt > previousAt)
      {
        const auto elapsed =
            std::chrono::duration_cast<std::chrono::nanoseconds>(snapshot.sampledAt - previousAt);
        snapshot.powerWatts = IntelPowerFromEnergyDelta(*energy.value - previousEnergy, elapsed);
      }
      else
        snapshot.powerWatts = GpuMeasurement<double>::TemporarilyUnavailable();
    }
    else
      snapshot.powerWatts = GpuMeasurement<double>::TemporarilyUnavailable();
    m_energyBaseline = std::make_tuple(authority, *energy.value, snapshot.sampledAt);
  }
  snapshot.graphicsClockHertz = IntelGraphicsFrequency(device->sysfsDevice, device->driver);
  snapshot.memoryClockHertz = GpuMeasurement<uint64_t>::Unsupported();
  return snapshot;
}

GpuMeasurement<double> IntelPowerFromEnergyDelta(uint64_t deltaMicrojoules,
                                                 std::chrono::nanoseconds elapsed) noexcept
{
  if (elapsed <= std::chrono::nanoseconds::zero())
    return GpuMeasurement<double>::TemporarilyUnavailable();
  const long double watts = static_cast<long double>(deltaMicrojoules) * 1000.0L /
                            static_cast<long double>(elapsed.count());
  if (!std::isfinite(watts) || watts > 5000.0L)
    return GpuMeasurement<double>::TemporarilyUnavailable();
  return GpuMeasurement<double>::Available(static_cast<double>(watts));
}

struct NvidiaGpuTelemetryProvider::Impl
{
  using Return = int;
  using Device = void*;
  using Init = Return (*)();
  using Shutdown = Return (*)();
  using GetByPci = Return (*)(const char*, Device*);
  using GetName = Return (*)(Device, char*, unsigned int);
  struct Utilization
  {
    unsigned int gpu;
    unsigned int memory;
  };
  struct Memory
  {
    unsigned long long total;
    unsigned long long free;
    unsigned long long used;
  };
  using GetUtilization = Return (*)(Device, Utilization*);
  using GetMemory = Return (*)(Device, Memory*);
  using GetTemperature = Return (*)(Device, unsigned int, unsigned int*);
  using GetPower = Return (*)(Device, unsigned int*);
  using GetClock = Return (*)(Device, unsigned int, unsigned int*);
  struct ProcessUtilization
  {
    unsigned int pid;
    unsigned long long timestamp;
    unsigned int sm;
    unsigned int memory;
    unsigned int encoder;
    unsigned int decoder;
  };
  using GetProcessUtilization = Return (*)(Device,
                                           ProcessUtilization*,
                                           unsigned int*,
                                           unsigned long long);

  explicit Impl(std::string path) : libraryPath(std::move(path)) {}
  ~Impl()
  {
    if (initialized && shutdown)
      static_cast<void>(shutdown());
    if (library)
      dlclose(library);
  }

  template<typename T>
  T Symbol(const char* name)
  {
    return reinterpret_cast<T>(dlsym(library, name));
  }

  bool Initialize()
  {
    if (attempted)
      return initialized;
    attempted = true;
    library = dlopen(libraryPath.c_str(), RTLD_LAZY | RTLD_LOCAL);
    if (!library)
      return false;
    init = Symbol<Init>("nvmlInit_v2");
    if (!init)
      init = Symbol<Init>("nvmlInit");
    shutdown = Symbol<Shutdown>("nvmlShutdown");
    getByPci = Symbol<GetByPci>("nvmlDeviceGetHandleByPciBusId_v2");
    if (!getByPci)
      getByPci = Symbol<GetByPci>("nvmlDeviceGetHandleByPciBusId");
    if (!init || !shutdown || !getByPci)
      return false;
    initialized = init() == 0;
    return initialized;
  }

  std::string libraryPath;
  void* library{};
  bool attempted{};
  bool initialized{};
  Init init{};
  Shutdown shutdown{};
  GetByPci getByPci{};
  unsigned long long lastProcessTimestamp{};
};

NvidiaGpuTelemetryProvider::NvidiaGpuTelemetryProvider(std::filesystem::path sysfsRoot,
                                                       std::string libraryPath)
  : m_resolver(std::move(sysfsRoot)),
    m_impl(std::make_unique<Impl>(std::move(libraryPath)))
{
}

NvidiaGpuTelemetryProvider::~NvidiaGpuTelemetryProvider() = default;

std::optional<GpuTelemetrySnapshot> NvidiaGpuTelemetryProvider::Collect(
    const GpuTelemetryDeviceAuthority& authority)
{
  if (!authority.IsValid())
    return std::nullopt;
  const auto physical = m_resolver.Resolve(authority.executionContext.physicalDevice);
  if (!physical || physical->vendorId != 0x10de || physical->driver != "nvidia" ||
      !m_impl->Initialize())
    return std::nullopt;

  Impl::Device handle{};
  if (m_impl->getByPci(physical->pciAddress.c_str(), &handle) != 0 || !handle)
    return std::nullopt;

  GpuTelemetrySnapshot snapshot;
  snapshot.executionContext = authority.executionContext;
  snapshot.deviceAuthorityGeneration = authority.publicationGeneration;
  snapshot.sampledAt = GpuTelemetrySnapshot::Clock::now();
  auto unavailable = [](int result)
  {
    return result == 3 ? GpuMeasurementState::UNSUPPORTED
                       : GpuMeasurementState::TEMPORARILY_UNAVAILABLE;
  };
  auto& api = *m_impl;
  if (auto function = api.Symbol<Impl::GetName>("nvmlDeviceGetName"))
  {
    std::array<char, 256> name{};
    const int result = function(handle, name.data(), static_cast<unsigned int>(name.size()));
    if (result == 0 && name[0] != '\0')
      snapshot.deviceName = GpuMeasurement<std::string>::Available(name.data());
    else
      snapshot.deviceName = result == 3 ? GpuMeasurement<std::string>::Unsupported()
                                        : GpuMeasurement<std::string>::TemporarilyUnavailable();
  }
  else
    snapshot.deviceName = GpuMeasurement<std::string>::Unsupported();

  if (auto function = api.Symbol<Impl::GetUtilization>("nvmlDeviceGetUtilizationRates"))
  {
    Impl::Utilization utilization{};
    const int result = function(handle, &utilization);
    snapshot.deviceGpuUtilisationPercent =
        result == 0 && utilization.gpu <= 100
            ? GpuMeasurement<double>::Available(utilization.gpu)
            : (result == 0 ? GpuMeasurement<double>::TemporarilyUnavailable()
                           : (unavailable(result) == GpuMeasurementState::UNSUPPORTED
                                  ? GpuMeasurement<double>::Unsupported()
                                  : GpuMeasurement<double>::TemporarilyUnavailable()));
  }
  else
    snapshot.deviceGpuUtilisationPercent = GpuMeasurement<double>::Unsupported();

  if (auto function = api.Symbol<Impl::GetMemory>("nvmlDeviceGetMemoryInfo"))
  {
    Impl::Memory memory{};
    const int result = function(handle, &memory);
    if (result == 0 && memory.total != 0 && memory.used <= memory.total)
    {
      snapshot.vramUsedBytes = GpuMeasurement<uint64_t>::Available(memory.used);
      snapshot.vramTotalBytes = GpuMeasurement<uint64_t>::Available(memory.total);
      snapshot.vramUtilisationPercent = GpuMeasurement<double>::Available(
          static_cast<double>(memory.used) * 100.0 / static_cast<double>(memory.total));
    }
    else
    {
      const bool unsupported = result == 3;
      snapshot.vramUsedBytes = unsupported ? GpuMeasurement<uint64_t>::Unsupported()
                                           : GpuMeasurement<uint64_t>::TemporarilyUnavailable();
      snapshot.vramTotalBytes = snapshot.vramUsedBytes;
      snapshot.vramUtilisationPercent = unsupported
                                            ? GpuMeasurement<double>::Unsupported()
                                            : GpuMeasurement<double>::TemporarilyUnavailable();
    }
  }
  else
  {
    snapshot.vramUsedBytes = GpuMeasurement<uint64_t>::Unsupported();
    snapshot.vramTotalBytes = GpuMeasurement<uint64_t>::Unsupported();
    snapshot.vramUtilisationPercent = GpuMeasurement<double>::Unsupported();
  }

  if (auto function = api.Symbol<Impl::GetTemperature>("nvmlDeviceGetTemperature"))
  {
    unsigned int temperature{};
    const int result = function(handle, 0, &temperature);
    snapshot.temperatureCelsius =
        result == 0 && temperature <= 200
            ? GpuMeasurement<double>::Available(temperature)
            : (result == 3 ? GpuMeasurement<double>::Unsupported()
                           : GpuMeasurement<double>::TemporarilyUnavailable());
  }
  else
    snapshot.temperatureCelsius = GpuMeasurement<double>::Unsupported();

  if (auto function = api.Symbol<Impl::GetPower>("nvmlDeviceGetPowerUsage"))
  {
    unsigned int milliwatts{};
    const int result = function(handle, &milliwatts);
    snapshot.powerWatts = result == 0 && milliwatts <= 2'000'000'000U
                              ? GpuMeasurement<double>::Available(milliwatts / 1000.0)
                              : (result == 3 ? GpuMeasurement<double>::Unsupported()
                                             : GpuMeasurement<double>::TemporarilyUnavailable());
  }
  else
    snapshot.powerWatts = GpuMeasurement<double>::Unsupported();

  if (auto function = api.Symbol<Impl::GetClock>("nvmlDeviceGetClockInfo"))
  {
    unsigned int mhz{};
    const int graphicsResult = function(handle, 0, &mhz);
    snapshot.graphicsClockHertz =
        graphicsResult == 0 && mhz <= 10'000'000U
            ? GpuMeasurement<uint64_t>::Available(static_cast<uint64_t>(mhz) * 1'000'000ULL)
            : GpuMeasurement<uint64_t>::TemporarilyUnavailable();
    mhz = 0;
    const int memoryResult = function(handle, 2, &mhz);
    snapshot.memoryClockHertz =
        memoryResult == 0 && mhz <= 10'000'000U
            ? GpuMeasurement<uint64_t>::Available(static_cast<uint64_t>(mhz) * 1'000'000ULL)
            : GpuMeasurement<uint64_t>::TemporarilyUnavailable();
  }
  else
  {
    snapshot.graphicsClockHertz = GpuMeasurement<uint64_t>::Unsupported();
    snapshot.memoryClockHertz = GpuMeasurement<uint64_t>::Unsupported();
  }

  // SM utilization is not graphics-engine utilization. NVML process samples are sparse and
  // expose decoder utilization separately; only a fresh Kodi PID decoder sample is meaningful.
  if (auto function = api.Symbol<Impl::GetProcessUtilization>("nvmlDeviceGetProcessUtilization"))
  {
    std::vector<Impl::ProcessUtilization> samples(64);
    unsigned int count = static_cast<unsigned int>(samples.size());
    int result = function(handle, samples.data(), &count, api.lastProcessTimestamp);
    if (result == 7 && count > samples.size() && count <= 4096)
    {
      samples.resize(count);
      result = function(handle, samples.data(), &count, api.lastProcessTimestamp);
    }
    if (result == 0 && count <= samples.size())
    {
      uint64_t newest = api.lastProcessTimestamp;
      std::optional<Impl::ProcessUtilization> newestKodiSample;
      for (unsigned int i = 0; i < count; ++i)
      {
        const auto& sample = samples[i];
        newest = std::max(newest, static_cast<uint64_t>(sample.timestamp));
        if (sample.pid == static_cast<unsigned int>(getpid()) &&
            sample.timestamp > api.lastProcessTimestamp && sample.decoder <= 100 &&
            (!newestKodiSample || sample.timestamp > newestKodiSample->timestamp))
          newestKodiSample = sample;
      }
      api.lastProcessTimestamp = newest;
      snapshot.kodiVideoEngineUtilisationPercent =
          newestKodiSample ? GpuMeasurement<double>::Available(newestKodiSample->decoder)
                           : GpuMeasurement<double>::TemporarilyUnavailable();
    }
    else if (result == 3)
      snapshot.kodiVideoEngineUtilisationPercent = GpuMeasurement<double>::Unsupported();
    else
      snapshot.kodiVideoEngineUtilisationPercent = GpuMeasurement<double>::TemporarilyUnavailable();
  }
  else
    snapshot.kodiVideoEngineUtilisationPercent = GpuMeasurement<double>::Unsupported();
  snapshot.kodiGraphicsUtilisationPercent = GpuMeasurement<double>::Unsupported();
  return snapshot;
}

LinuxGpuTelemetryProvider::LinuxGpuTelemetryProvider(std::filesystem::path sysfsRoot,
                                                     std::string nvmlLibrary)
  : m_resolver(sysfsRoot),
    m_amd(sysfsRoot),
    m_intel(sysfsRoot),
    m_nvidia(std::move(sysfsRoot), std::move(nvmlLibrary))
{
}

std::optional<GpuTelemetrySnapshot> LinuxGpuTelemetryProvider::Collect(
    const GpuTelemetryDeviceAuthority& authority)
{
  if (!authority.IsValid())
    return std::nullopt;
  const auto device = m_resolver.Resolve(authority.executionContext.physicalDevice);
  if (!device)
    return std::nullopt;
  if (device->vendorId == 0x1002 && device->driver == "amdgpu")
    return m_amd.Collect(authority);
  if (device->vendorId == 0x8086 && (device->driver == "i915" || device->driver == "xe"))
    return m_intel.Collect(authority);
  if (device->vendorId == 0x10de && device->driver == "nvidia")
    return m_nvidia.Collect(authority);
  return std::nullopt;
}

std::optional<DrmClientFdInfo> ParseDrmClientFdInfo(std::string_view text)
{
  DrmClientFdInfo result;
  std::map<std::string, uint32_t, std::less<>> capacities;
  std::map<std::string, uint64_t, std::less<>> totals;
  bool sawDriver = false;
  bool sawPci = false;
  bool sawClient = false;
  size_t offset = 0;
  while (offset <= text.size())
  {
    const auto lineEnd = text.find('\n', offset);
    auto line = text.substr(offset, lineEnd == std::string_view::npos ? text.size() - offset
                                                                      : lineEnd - offset);
    offset = lineEnd == std::string_view::npos ? text.size() + 1 : lineEnd + 1;
    const auto colon = line.find(':');
    if (colon == std::string_view::npos)
      continue;
    const auto key = line.substr(0, colon);
    auto value = line.substr(colon + 1);
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front())))
      value.remove_prefix(1);
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back())))
      value.remove_suffix(1);

    if (key == "drm-driver")
    {
      result.driver = value;
      sawDriver = !value.empty();
      continue;
    }
    if (key == "drm-pdev")
    {
      result.pciAddress = value;
      sawPci = !value.empty();
      continue;
    }
    if (key == "drm-client-id")
    {
      const auto id = ParseUnsigned(value);
      if (!id)
        return std::nullopt;
      result.clientId = *id;
      sawClient = true;
      continue;
    }

    constexpr std::string_view capacityPrefix{"drm-engine-capacity-"};
    if (key.starts_with(capacityPrefix))
    {
      const std::string engine{key.substr(capacityPrefix.size())};
      const auto capacity = ParseUnsigned(value);
      if (engine.empty() || !capacity || *capacity == 0 || *capacity > UINT32_MAX)
        capacities[engine] = 0;
      else
        capacities[engine] = static_cast<uint32_t>(*capacity);
      continue;
    }

    constexpr std::string_view totalCyclesPrefix{"drm-total-cycles-"};
    if (key.starts_with(totalCyclesPrefix))
    {
      const std::string engine{key.substr(totalCyclesPrefix.size())};
      const auto total = ParseUnsigned(value);
      if (engine.empty() || !total)
        totals[engine] = 0;
      else
        totals[engine] = *total;
      continue;
    }

    constexpr std::string_view cyclesPrefix{"drm-cycles-"};
    if (key.starts_with(cyclesPrefix))
    {
      const std::string engine{key.substr(cyclesPrefix.size())};
      auto& counter = result.engines[engine];
      counter.unit = DrmEngineCounter::Unit::CYCLES;
      const auto cycles = ParseUnsigned(value);
      if (engine.empty() || !cycles)
        counter.valid = false;
      else
        counter.cumulativeCycles = *cycles;
      continue;
    }

    constexpr std::string_view enginePrefix{"drm-engine-"};
    if (!key.starts_with(enginePrefix))
      continue;
    const std::string engine{key.substr(enginePrefix.size())};
    if (engine.empty())
      continue;
    const auto separator = value.find_first_of(" \t");
    const auto number = value.substr(0, separator);
    auto& counter = result.engines[engine];
    if (counter.unit == DrmEngineCounter::Unit::CYCLES)
    {
      counter.valid = false;
      continue;
    }
    if (separator == std::string_view::npos)
    {
      counter.valid = false;
      continue;
    }
    auto unit = value.substr(separator + 1);
    while (!unit.empty() && std::isspace(static_cast<unsigned char>(unit.front())))
      unit.remove_prefix(1);
    while (!unit.empty() && std::isspace(static_cast<unsigned char>(unit.back())))
      unit.remove_suffix(1);
    const auto parsed = ParseUnsigned(number);
    if (!parsed || unit != "ns")
      counter.valid = false;
    else if (counter.valid)
      counter.cumulativeNanoseconds = *parsed;
  }

  if (!sawDriver || !sawPci || !sawClient)
    return std::nullopt;
  for (auto& [engine, counter] : result.engines)
  {
    if (counter.unit == DrmEngineCounter::Unit::CYCLES)
    {
      const auto total = totals.find(engine);
      if (total == totals.end() || total->second == 0)
        counter.valid = false;
      else
        counter.totalCycles = total->second;
    }
    if (const auto capacity = capacities.find(engine); capacity != capacities.end())
    {
      if (capacity->second == 0)
        counter.valid = false;
      else
        counter.capacity = capacity->second;
    }
  }
  return result;
}

std::vector<QualifiedDrmClient> DeduplicateDrmClients(
    const std::vector<DrmClientFdInfo>& descriptors,
    std::string_view expectedDriver,
    std::string_view expectedPciAddress,
    KODI::RENDERING::GraphicsPhysicalDeviceIdentity expectedPhysicalDevice)
{
  if (!expectedPhysicalDevice.IsValid() || expectedDriver.empty() || expectedPciAddress.empty())
    return {};
  using Key = std::tuple<std::string, uint64_t, uint64_t>;
  std::map<Key, QualifiedDrmClient> clients;
  for (const auto& descriptor : descriptors)
  {
    if (descriptor.driver != expectedDriver || descriptor.pciAddress != expectedPciAddress)
      continue;
    const Key key{descriptor.driver, expectedPhysicalDevice.value, descriptor.clientId};
    auto [client, inserted] = clients.try_emplace(key, QualifiedDrmClient{descriptor.driver,
                                                                          descriptor.pciAddress,
                                                                          expectedPhysicalDevice,
                                                                          descriptor.clientId,
                                                                          {}});
    for (const auto& [engine, counter] : descriptor.engines)
    {
      auto [stored, newEngine] = client->second.engines.try_emplace(engine, counter);
      if (newEngine)
        continue;
      if (!stored->second.valid || !counter.valid || stored->second.capacity != counter.capacity ||
          stored->second.unit != counter.unit)
      {
        stored->second.valid = false;
        continue;
      }
      stored->second.cumulativeNanoseconds =
          std::max(stored->second.cumulativeNanoseconds, counter.cumulativeNanoseconds);
      stored->second.cumulativeCycles =
          std::max(stored->second.cumulativeCycles, counter.cumulativeCycles);
      stored->second.totalCycles = std::max(stored->second.totalCycles, counter.totalCycles);
    }
  }
  std::vector<QualifiedDrmClient> result;
  result.reserve(clients.size());
  for (auto& [key, client] : clients)
    result.emplace_back(std::move(client));
  return result;
}

std::vector<QualifiedDrmClient> ReadProcessDrmClients(const LinuxDrmDevice& device,
                                                      std::filesystem::path fdinfoDirectory)
{
  if (!device.identity.IsValid() || device.driver.empty() || device.pciAddress.empty())
    return {};
  std::vector<DrmClientFdInfo> descriptors;
  std::error_code error;
  std::filesystem::directory_iterator it(fdinfoDirectory, error), end;
  for (; !error && it != end; it.increment(error))
  {
    const auto filename = it->path().filename().string();
    if (filename.empty() || !std::all_of(filename.begin(), filename.end(),
                                         [](unsigned char c) { return std::isdigit(c); }))
      continue;
    std::ifstream input(it->path());
    if (!input)
      continue;
    std::string contents{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
    if (auto parsed = ParseDrmClientFdInfo(contents))
      descriptors.emplace_back(std::move(*parsed));
  }
  return DeduplicateDrmClients(descriptors, device.driver, device.pciAddress, device.identity);
}

AmdVideoEngineSemantics ClassifyAmdVideoEngine(uint32_t pciDeviceId) noexcept
{
  // VCN 4.0 and later use the VCN_ENC class for the unified decode/encode ring.
  // Keep this list limited to PCI families whose IP mapping is qualified in the kernel.
  switch (pciDeviceId)
  {
    case 0x7448: // Navi 31 VCN 4.0
    case 0x7449:
    case 0x744a:
    case 0x744b:
    case 0x744c:
    case 0x745e:
    case 0x7460: // Navi 32 VCN 4.0
    case 0x7461:
    case 0x7470:
    case 0x747e:
    case 0x7480: // Navi 33 VCN 4.0
    case 0x7481:
    case 0x7483:
    case 0x7489:
    case 0x748b:
    case 0x7499:
    case 0x7550: // Navi 44 VCN 5.0 unified ring.
      return AmdVideoEngineSemantics::UNIFIED_ENCODE_CLASS_ENGINE;
    case 0x67df: // Polaris 10 exposes distinct UVD and VCE classes.
    case 0x731f: // Navi 10 VCN 2.0 exposes distinct decode and encode classes.
      return AmdVideoEngineSemantics::LEGACY_DECODE_ENGINE;
    default:
      return AmdVideoEngineSemantics::UNKNOWN;
  }
}

void LinuxDrmClientAccounting::Reset() noexcept
{
  m_authority.reset();
  m_previousSampleAt.reset();
  m_previousClients.clear();
}

GpuEngineActivity LinuxDrmClientAccounting::Sample(
    const GpuTelemetryDeviceAuthority& authority,
    std::string_view expectedDriver,
    const std::vector<QualifiedDrmClient>& clients,
    AmdVideoEngineSemantics videoSemantics,
    GpuTelemetrySnapshot::Clock::time_point sampledAt)
{
  GpuEngineActivity unavailable{GpuMeasurement<double>::TemporarilyUnavailable(),
                                GpuMeasurement<double>::TemporarilyUnavailable()};
  if (!authority.IsValid() || expectedDriver.empty())
  {
    Reset();
    return {GpuMeasurement<double>::Unsupported(), GpuMeasurement<double>::Unsupported()};
  }

  if (!m_authority || *m_authority != authority)
  {
    m_authority = authority;
    m_previousSampleAt = sampledAt;
    m_previousClients.clear();
    for (const auto& client : clients)
    {
      if (client.physicalDevice == authority.executionContext.physicalDevice)
      {
        if (client.driver != expectedDriver)
          continue;
        m_previousClients.emplace(ClientKey{client.driver, client.physicalDevice, client.clientId},
                                  client);
      }
    }
    return unavailable;
  }
  if (!m_previousSampleAt || sampledAt <= *m_previousSampleAt)
  {
    m_previousSampleAt = sampledAt;
    m_previousClients.clear();
    for (const auto& client : clients)
    {
      if (client.physicalDevice == authority.executionContext.physicalDevice)
      {
        if (client.driver != expectedDriver)
          continue;
        m_previousClients.emplace(ClientKey{client.driver, client.physicalDevice, client.clientId},
                                  client);
      }
    }
    return unavailable;
  }

  const long double elapsedNs =
      std::chrono::duration<long double, std::nano>(sampledAt - *m_previousSampleAt).count();
  const auto graphicsNamesFor = [](std::string_view driver) -> std::vector<std::string_view>
  {
    if (driver == "amdgpu")
      return {"gfx"};
    if (driver == "i915")
      return {"render"};
    if (driver == "xe")
      return {"rcs"};
    return {};
  };
  const auto videoNamesFor =
      [videoSemantics](std::string_view driver) -> std::vector<std::string_view>
  {
    if (driver == "amdgpu")
    {
      if (videoSemantics == AmdVideoEngineSemantics::UNIFIED_ENCODE_CLASS_ENGINE)
        return {"enc"};
      return {"dec"};
    }
    if (driver == "i915")
      return {"video"};
    if (driver == "xe")
      return {"vcs"};
    return {};
  };
  const auto previous = m_previousClients;
  std::map<ClientKey, QualifiedDrmClient> current;
  for (const auto& client : clients)
  {
    if (client.physicalDevice != authority.executionContext.physicalDevice ||
        client.driver != expectedDriver)
      continue;
    current.emplace(ClientKey{client.driver, client.physicalDevice, client.clientId}, client);
  }

  struct DeltaResult
  {
    bool hasCounter{};
    bool incomplete{};
    uint32_t capacity{};
    uint64_t nanoseconds{};
    uint64_t cycles{};
    uint64_t totalCycles{};
    DrmEngineCounter::Unit unit{DrmEngineCounter::Unit::NANOSECONDS};
  };
  const auto calculate = [&](const std::vector<std::string_view>& names)
  {
    DeltaResult result;
    if (names.empty())
    {
      result.incomplete = false;
      return result;
    }
    for (const auto& [key, currentClient] : current)
    {
      const auto priorClient = previous.find(key);
      for (const auto engine : names)
      {
        const auto currentCounter = currentClient.engines.find(engine);
        const auto priorCounter =
            priorClient == previous.end()
                ? std::map<std::string, DrmEngineCounter, std::less<>>::const_iterator{}
                : priorClient->second.engines.find(engine);
        const bool currentHas = currentCounter != currentClient.engines.end();
        const bool priorHas =
            priorClient != previous.end() && priorCounter != priorClient->second.engines.end();
        if (!currentHas)
        {
          if (priorHas)
            result.incomplete = true;
          continue;
        }
        const bool hadCounter = result.hasCounter;
        result.hasCounter = true;
        if (!currentCounter->second.valid || currentCounter->second.capacity == 0 || !priorHas ||
            !priorCounter->second.valid ||
            priorCounter->second.capacity != currentCounter->second.capacity ||
            priorCounter->second.unit != currentCounter->second.unit)
        {
          result.incomplete = true;
          continue;
        }
        if (hadCounter && result.unit != currentCounter->second.unit)
        {
          result.incomplete = true;
          continue;
        }
        result.unit = currentCounter->second.unit;
        if (result.capacity != 0 && result.capacity != currentCounter->second.capacity)
        {
          result.incomplete = true;
          continue;
        }
        result.capacity = currentCounter->second.capacity;
        if (result.unit == DrmEngineCounter::Unit::NANOSECONDS)
        {
          if (priorCounter->second.cumulativeNanoseconds >
              currentCounter->second.cumulativeNanoseconds)
          {
            result.incomplete = true;
            continue;
          }
          const uint64_t delta = currentCounter->second.cumulativeNanoseconds -
                                 priorCounter->second.cumulativeNanoseconds;
          if (delta > std::numeric_limits<uint64_t>::max() - result.nanoseconds)
            result.incomplete = true;
          else
            result.nanoseconds += delta;
        }
        else
        {
          if (priorCounter->second.cumulativeCycles > currentCounter->second.cumulativeCycles ||
              priorCounter->second.totalCycles > currentCounter->second.totalCycles ||
              currentCounter->second.totalCycles == 0)
          {
            result.incomplete = true;
            continue;
          }
          const uint64_t busyDelta =
              currentCounter->second.cumulativeCycles - priorCounter->second.cumulativeCycles;
          const uint64_t clockDelta =
              currentCounter->second.totalCycles - priorCounter->second.totalCycles;
          if (busyDelta > std::numeric_limits<uint64_t>::max() - result.cycles)
            result.incomplete = true;
          else
          {
            result.cycles += busyDelta;
            result.totalCycles = std::max(result.totalCycles, clockDelta);
          }
        }
      }
    }
    for (const auto& [key, oldClient] : previous)
    {
      if (current.contains(key))
        continue;
      for (const auto engine : names)
      {
        if (oldClient.engines.contains(engine))
          result.incomplete = true;
      }
    }
    return result;
  };
  const auto toMeasurement = [elapsedNs](const DeltaResult& delta, bool expected)
  {
    if (!expected)
      return GpuMeasurement<double>::Unsupported();
    if (delta.incomplete || !delta.hasCounter || delta.capacity == 0)
      return GpuMeasurement<double>::TemporarilyUnavailable();
    long double numerator{};
    long double denominator{};
    if (delta.unit == DrmEngineCounter::Unit::NANOSECONDS)
    {
      numerator = delta.nanoseconds;
      denominator = elapsedNs * static_cast<long double>(delta.capacity);
    }
    else
    {
      numerator = delta.cycles;
      denominator = static_cast<long double>(delta.totalCycles) * delta.capacity;
    }
    if (denominator <= 0 || numerator > denominator)
      return GpuMeasurement<double>::TemporarilyUnavailable();
    const double percent = static_cast<double>(numerator * 100.0L / denominator);
    if (!std::isfinite(percent) || percent < 0 || percent > 100)
      return GpuMeasurement<double>::TemporarilyUnavailable();
    return GpuMeasurement<double>::Available(percent);
  };
  std::vector<std::string_view> graphicsNames;
  std::vector<std::string_view> videoNames;
  graphicsNames = graphicsNamesFor(expectedDriver);
  videoNames = videoNamesFor(expectedDriver);
  const auto graphicsDelta = calculate(graphicsNames);
  const auto videoDelta = calculate(videoNames);
  GpuEngineActivity result{toMeasurement(graphicsDelta, !graphicsNames.empty()),
                           toMeasurement(videoDelta, !videoNames.empty())};

  m_previousSampleAt = sampledAt;
  m_previousClients = std::move(current);
  return result;
}

} // namespace KODI::UTILS

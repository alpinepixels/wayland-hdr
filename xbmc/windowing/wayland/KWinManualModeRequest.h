#pragma once

#include "KWinPhysicalModeCatalogue.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace KODI::WINDOWING::WAYLAND
{

struct KWinManualModeRequest
{
  std::uint64_t requestSequence{};
  std::uint64_t presentationSurfaceGeneration{};
  std::uint32_t waylandOutputGlobal{};
  std::uint64_t catalogueGeneration{};
  std::string uuid;
  std::string edidDigest;
  std::uint64_t deviceLifetime{};
  std::uint64_t nativeModeIdentity{};
  std::int32_t width{};
  std::int32_t height{};
  std::int32_t refreshMilliHz{};

  bool operator==(const KWinManualModeRequest&) const = default;
};

enum class KWinManualModeRequestStatus
{
  ACCEPT,
  DISABLED,
  INVALID,
  STALE_AUTHORITY,
  OUTPUT_REPLICATED,
  MODE_NOT_FOUND,
  AMBIGUOUS_MODE
};

[[nodiscard]] inline bool KWinNativeTransactionGateEnabled(const char* value)
{
  return value && std::string_view(value) == "QUALIFIED_MANUAL_REQUESTS";
}

[[nodiscard]] inline std::optional<KWinManualModeRequest> ParseKWinManualModeRequest(
    std::string_view line)
{
  std::array<std::string_view, 11> tokens{};
  std::size_t count = 0;
  std::size_t cursor = 0;
  while (cursor < line.size())
  {
    while (cursor < line.size() && (line[cursor] == ' ' || line[cursor] == '\t' ||
                                    line[cursor] == '\r' || line[cursor] == '\n'))
      ++cursor;
    if (cursor == line.size())
      break;
    if (count == tokens.size())
      return std::nullopt;
    const auto start = cursor;
    while (cursor < line.size() && line[cursor] != ' ' && line[cursor] != '\t' &&
           line[cursor] != '\r' && line[cursor] != '\n')
      ++cursor;
    tokens[count] = line.substr(start, cursor - start);
    ++count;
  }

  const auto parseUnsigned = [&](std::size_t index, std::uint64_t& value) {
    const auto token = tokens[index];
    if (token.empty() || token.front() == '+' || token.front() == '-')
      return false;
    const auto [end, error] = std::from_chars(token.data(), token.data() + token.size(), value, 10);
    return error == std::errc{} && end == token.data() + token.size();
  };
  const auto identityTokenValid = [](std::string_view token) {
    if (token.empty() || token.size() > 128)
      return false;
    return std::all_of(token.begin(), token.end(), [](unsigned char value) {
      return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') ||
             (value >= '0' && value <= '9') || value == '-' || value == '_' ||
             value == '.' || value == ':';
    });
  };

  std::uint64_t values[9]{};
  constexpr std::array<std::size_t, 9> numericTokenIndices{0, 1, 2, 3, 6, 7, 8, 9, 10};
  bool numericValid = count == tokens.size();
  for (std::size_t i = 0; numericValid && i < numericTokenIndices.size(); ++i)
    numericValid = parseUnsigned(numericTokenIndices[i], values[i]);
  if (!numericValid || !identityTokenValid(tokens[4]) || !identityTokenValid(tokens[5]) ||
      values[0] == 0 || values[1] == 0 || values[2] == 0 ||
      values[2] > std::numeric_limits<std::uint32_t>::max() || values[3] == 0 ||
      values[4] == 0 || values[5] == 0 || values[6] == 0 || values[7] == 0 ||
      values[8] == 0 ||
      values[6] > static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max()) ||
      values[7] > static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max()) ||
      values[8] > static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max()))
    return std::nullopt;
  return KWinManualModeRequest{values[0], values[1], static_cast<std::uint32_t>(values[2]),
                               values[3], std::string(tokens[4]), std::string(tokens[5]),
                               values[4], values[5],
                               static_cast<std::int32_t>(values[6]),
                               static_cast<std::int32_t>(values[7]),
                               static_cast<std::int32_t>(values[8])};
}

[[nodiscard]] inline bool KWinRequestSequenceIsNew(const KWinManualModeRequest& request,
                                                     std::uint64_t lastSequence)
{
  return request.requestSequence > lastSequence;
}

[[nodiscard]] inline bool KWinOutputCanBeChangedIndependently(
    const KWinQualifiedPhysicalModeCatalogue& catalogue,
    const std::vector<KWinOutputDeviceEvidence>& devices)
{
  if (!catalogue.replicationSourceKnown || !catalogue.replicationSourceUuid.empty())
    return false;

  std::size_t selectedMatches = 0;
  for (const auto& device : devices)
  {
    if (!device.complete || !device.replicationSourceKnown)
      return false;
    if (device.deviceLifetime == catalogue.deviceLifetime && device.uuid == catalogue.uuid)
    {
      ++selectedMatches;
      if (!device.replicationSourceUuid.empty())
        return false;
    }
    else if (device.replicationSourceUuid == catalogue.uuid)
      return false;
  }
  return selectedMatches == 1;
}

[[nodiscard]] inline KWinManualModeRequestStatus ValidateKWinManualModeRequest(
    const KWinManualModeRequest& request,
    bool gateEnabled,
    const KWinQualifiedPhysicalModeCatalogue& catalogue,
    const std::vector<KWinOutputDeviceEvidence>& devices,
    const KWinQualifiedPhysicalMode*& targetMode)
{
  targetMode = nullptr;
  if (!gateEnabled)
    return KWinManualModeRequestStatus::DISABLED;
  if (request.requestSequence == 0 || request.presentationSurfaceGeneration == 0 ||
      request.waylandOutputGlobal == 0 || request.catalogueGeneration == 0 ||
      request.deviceLifetime == 0 || request.nativeModeIdentity == 0 || request.width <= 0 ||
      request.height <= 0 || request.refreshMilliHz <= 0)
    return KWinManualModeRequestStatus::INVALID;
  if (request.presentationSurfaceGeneration != catalogue.presentationSurfaceGeneration ||
      request.waylandOutputGlobal != catalogue.waylandOutputGlobal ||
      request.catalogueGeneration != catalogue.catalogueGeneration ||
      request.uuid != catalogue.uuid || request.edidDigest != catalogue.edidDigest ||
      request.deviceLifetime != catalogue.deviceLifetime)
    return KWinManualModeRequestStatus::STALE_AUTHORITY;
  if (!KWinOutputCanBeChangedIndependently(catalogue, devices))
    return KWinManualModeRequestStatus::OUTPUT_REPLICATED;

  std::size_t matches = 0;
  for (const auto& mode : catalogue.modes)
  {
    if (mode.nativeModeIdentity == request.nativeModeIdentity && mode.width == request.width &&
        mode.height == request.height && mode.refreshMilliHz == request.refreshMilliHz)
    {
      ++matches;
      targetMode = &mode;
    }
  }
  if (matches == 0)
    return KWinManualModeRequestStatus::MODE_NOT_FOUND;
  if (matches != 1)
  {
    targetMode = nullptr;
    return KWinManualModeRequestStatus::AMBIGUOUS_MODE;
  }
  return KWinManualModeRequestStatus::ACCEPT;
}

} // namespace KODI::WINDOWING::WAYLAND

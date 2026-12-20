/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>
#include <cstdio>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace KODI::RENDERING
{

/*!
 * \brief A GPU model as the graphics API reports it: PCI-style vendor and device IDs.
 *
 * The model, not a bus address, is what the user chooses, so a choice stays valid whichever
 * slot, port or bus (PCI, platform, USB) the GPU uses. Two installed GPUs of the same model are
 * not distinguished; the first one the graphics API reports is used.
 */
struct GraphicsRenderDeviceModel
{
  uint32_t vendorId{};
  uint32_t deviceId{};

  [[nodiscard]] bool IsValid() const noexcept { return vendorId != 0; }
  friend bool operator==(const GraphicsRenderDeviceModel&,
                         const GraphicsRenderDeviceModel&) = default;
};

//! Stored setting value for a model: "vvvv:dddd" in lowercase hex.
[[nodiscard]] inline std::string MakeGraphicsRenderDeviceKey(GraphicsRenderDeviceModel model)
{
  char key[24]{};
  std::snprintf(key, sizeof(key), "%04x:%04x", model.vendorId, model.deviceId);
  return key;
}

//! Parse a stored "vvvv:dddd" value. Anything else (including "auto") is no model.
[[nodiscard]] inline std::optional<GraphicsRenderDeviceModel> ParseGraphicsRenderDeviceKey(
    std::string_view key)
{
  const auto separator = key.find(':');
  if (separator == std::string_view::npos || separator == 0 || separator + 1 >= key.size())
    return std::nullopt;
  const auto parse = [](std::string_view hex) -> std::optional<uint32_t>
  {
    if (hex.size() > 8)
      return std::nullopt;
    uint32_t value = 0;
    for (const char c : hex)
    {
      value <<= 4;
      if (c >= '0' && c <= '9')
        value |= static_cast<uint32_t>(c - '0');
      else if (c >= 'a' && c <= 'f')
        value |= static_cast<uint32_t>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F')
        value |= static_cast<uint32_t>(c - 'A' + 10);
      else
        return std::nullopt;
    }
    return value;
  };
  const auto vendor = parse(key.substr(0, separator));
  const auto device = parse(key.substr(separator + 1));
  if (!vendor || !device || *vendor == 0)
    return std::nullopt;
  return GraphicsRenderDeviceModel{*vendor, *device};
}

enum class GraphicsRenderDeviceKind
{
  OTHER,
  INTEGRATED,
  DISCRETE,
};

struct GraphicsRenderDeviceInfo
{
  GraphicsRenderDeviceModel model;
  std::string name;
  GraphicsRenderDeviceKind kind{GraphicsRenderDeviceKind::OTHER};
  //! The GPU the compositor reported for this window, i.e. the one driving the display.
  bool drivesDisplay{};
  //! The GPU this Kodi session renders on.
  bool inUse{};
};

/*!
 * \brief GPUs the renderer found usable when it last created its device.
 *
 * Published by the renderer from its own enumeration and read by the settings dialog. It lists
 * what this session actually found, never a guess.
 */
class CGraphicsRenderDeviceInventory
{
public:
  static void Publish(std::vector<GraphicsRenderDeviceInfo> devices)
  {
    std::lock_guard lock(Mutex());
    Devices() = std::move(devices);
  }

  [[nodiscard]] static std::vector<GraphicsRenderDeviceInfo> Snapshot()
  {
    std::lock_guard lock(Mutex());
    return Devices();
  }

private:
  static std::mutex& Mutex()
  {
    static std::mutex mutex;
    return mutex;
  }
  static std::vector<GraphicsRenderDeviceInfo>& Devices()
  {
    static std::vector<GraphicsRenderDeviceInfo> devices;
    return devices;
  }
};

} // namespace KODI::RENDERING

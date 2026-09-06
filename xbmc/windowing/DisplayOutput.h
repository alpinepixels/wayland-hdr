/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/Geometry.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace KODI
{
namespace WINDOWING
{

//! Backend-neutral identity and descriptive metadata for one physical output.
struct DisplayOutputIdentity
{
  std::optional<std::string> backendId;
  std::optional<std::string> displayName;
  std::optional<std::string> make;
  std::optional<std::string> model;
  std::optional<std::string> serial;

  bool operator==(const DisplayOutputIdentity&) const = default;

  [[nodiscard]] bool HasBackendId() const
  {
    return backendId && !backendId->empty();
  }
};

//! Exact refresh representation used by observed physical output modes.
struct PhysicalDisplayMode
{
  CSizeInt pixelExtent;
  std::int32_t refreshMilliHz{0};
  bool current{false};
  bool preferred{false};

  //! Mode equivalence excludes observation flags, which may change independently.
  [[nodiscard]] bool Equivalent(const PhysicalDisplayMode& other) const
  {
    return pixelExtent == other.pixelExtent && refreshMilliHz == other.refreshMilliHz;
  }

  bool operator==(const PhysicalDisplayMode&) const = default;
};

struct DisplayOutputGeneration
{
  std::uint64_t value{0};

  [[nodiscard]] bool IsValid() const { return value != 0; }
  bool operator==(const DisplayOutputGeneration&) const = default;
};

//! A platform-neutral observation; publication and generation ownership stay platform-side.
struct DisplayOutputSnapshot
{
  DisplayOutputIdentity identity;
  std::optional<PhysicalDisplayMode> currentMode;
  std::optional<PhysicalDisplayMode> preferredMode;
  std::vector<PhysicalDisplayMode> advertisedModes;
  std::optional<CSizeInt> physicalMillimeterExtent;
  std::optional<DisplayOutputGeneration> generation;

  bool operator==(const DisplayOutputSnapshot&) const = default;
};

//! Compare observed output data without considering publication generation.
inline bool SameDisplayOutputSnapshotPayload(const DisplayOutputSnapshot& lhs,
                                             const DisplayOutputSnapshot& rhs)
{
  return lhs.identity == rhs.identity && lhs.currentMode == rhs.currentMode &&
         lhs.preferredMode == rhs.preferredMode && lhs.advertisedModes == rhs.advertisedModes &&
         lhs.physicalMillimeterExtent == rhs.physicalMillimeterExtent;
}

} // namespace WINDOWING
} // namespace KODI

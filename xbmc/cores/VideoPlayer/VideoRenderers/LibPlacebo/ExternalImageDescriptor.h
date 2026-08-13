/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!\brief Handle class intentionally limited to presently useful external images. */
enum class ExternalImageHandleClass
{
  NONE,
  POSIX_FILE_DESCRIPTOR,
};

enum class ExternalImageHandleDisposition
{
  INVALID,
  BORROWED,
  TRANSFERRED,
};

/*!\brief Non-owning description of one externally-backed image handle. */
struct ExternalImageHandleReference
{
  ExternalImageHandleClass handleClass{ExternalImageHandleClass::NONE};
  int64_t value{-1};
  ExternalImageHandleDisposition disposition{ExternalImageHandleDisposition::INVALID};

  [[nodiscard]] bool IsValid() const
  {
    return handleClass == ExternalImageHandleClass::POSIX_FILE_DESCRIPTOR && value >= 0 &&
           disposition != ExternalImageHandleDisposition::INVALID;
  }
};

/*!\brief Opaque source-format code supplied by the source/exporter contract. */
struct ExternalImageFormat
{
  uint32_t value{};

  [[nodiscard]] bool IsValid() const { return value != 0; }
  [[nodiscard]] bool operator==(const ExternalImageFormat& other) const
  {
    return value == other.value;
  }
};

struct ExternalImageObjectDescriptor
{
  ExternalImageHandleReference handle;
  uint64_t size{};
  std::optional<uint64_t> modifier;

  [[nodiscard]] bool IsStructurallyValid() const { return handle.IsValid() && size != 0; }
};

struct ExternalImagePlaneDescriptor
{
  uint32_t objectIndex{};
  uint64_t offset{};
  uint64_t stride{};
};

/*!\brief Neutral descriptor consumed later by an external-image importer. */
struct ExternalImageDescriptor
{
  uint32_t width{};
  uint32_t height{};
  ExternalImageFormat format;
  std::vector<ExternalImageObjectDescriptor> objects;
  std::vector<ExternalImagePlaneDescriptor> planes;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    if (width == 0 || height == 0 || !format.IsValid() || objects.empty() || planes.empty())
      return false;

    for (const auto& object : objects)
    {
      if (!object.IsStructurallyValid())
        return false;
    }
    for (const auto& plane : planes)
    {
      if (plane.objectIndex >= objects.size() || plane.stride == 0)
        return false;
    }
    return true;
  }
};

} // namespace KODI::VIDEO::LIBPLACEBO

/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "platform/posix/utils/FileHandle.h"

#include <array>
#include <cstdint>
#include <utility>
#include <vector>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!\brief Passive diagnostic class; ownership is carried by ExternalImageHandle. */
enum class ExternalImageHandleClass
{
  NONE,
  POSIX_FILE_DESCRIPTOR,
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

/*!\brief The DRM modifier is either explicit or deliberately unknown. */
enum class ExternalImageModifierState
{
  INVALID,
  IMPLICIT_OR_UNKNOWN,
  EXPLICIT,
};

struct ExternalImageModifier
{
  ExternalImageModifierState state{ExternalImageModifierState::INVALID};
  uint64_t value{};

  [[nodiscard]] static ExternalImageModifier ImplicitOrUnknown()
  {
    return {ExternalImageModifierState::IMPLICIT_OR_UNKNOWN, 0};
  }
  [[nodiscard]] static ExternalImageModifier Explicit(uint64_t modifier)
  {
    return {ExternalImageModifierState::EXPLICIT, modifier};
  }
  [[nodiscard]] bool IsValid() const { return state != ExternalImageModifierState::INVALID; }
  [[nodiscard]] bool operator==(const ExternalImageModifier& other) const
  {
    return state == other.state && value == other.value;
  }
};

/*!\brief Move-only caller-owned POSIX DMA-BUF descriptor. */
class ExternalImageHandle
{
public:
  ExternalImageHandle() = default;
  explicit ExternalImageHandle(int fd) : m_fd(fd) {}
  ExternalImageHandle(const ExternalImageHandle&) = delete;
  ExternalImageHandle& operator=(const ExternalImageHandle&) = delete;
  ExternalImageHandle(ExternalImageHandle&&) noexcept = default;
  ExternalImageHandle& operator=(ExternalImageHandle&&) noexcept = default;

  [[nodiscard]] bool IsValid() const { return static_cast<bool>(m_fd); }
  [[nodiscard]] ExternalImageHandleClass HandleClass() const
  {
    return IsValid() ? ExternalImageHandleClass::POSIX_FILE_DESCRIPTOR
                     : ExternalImageHandleClass::NONE;
  }
  [[nodiscard]] int Get() const { return m_fd; }
  [[nodiscard]] int Release() { return m_fd.release(); }
  void Reset() { m_fd.reset(); }

private:
  KODI::UTILS::POSIX::CFileHandle m_fd;
};

struct ExternalImageObjectDescriptor
{
  ExternalImageHandle handle;
  uint64_t size{};
  ExternalImageModifier modifier;

  ExternalImageObjectDescriptor() = default;
  ExternalImageObjectDescriptor(ExternalImageHandle handle_, uint64_t size_, ExternalImageModifier modifier_)
    : handle(std::move(handle_)), size(size_), modifier(modifier_)
  {
  }
  ExternalImageObjectDescriptor(const ExternalImageObjectDescriptor&) = delete;
  ExternalImageObjectDescriptor& operator=(const ExternalImageObjectDescriptor&) = delete;
  ExternalImageObjectDescriptor(ExternalImageObjectDescriptor&&) noexcept = default;
  ExternalImageObjectDescriptor& operator=(ExternalImageObjectDescriptor&&) noexcept = default;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return handle.IsValid() && size != 0 && modifier.IsValid();
  }
};

/*!\brief One separately importable, one-plane external image/layer. */
struct ExternalImageLayerDescriptor
{
  uint32_t planeIndex{};
  ExternalImageFormat format;
  uint32_t objectIndex{};
  uint64_t offset{};
  uint64_t stride{};
  uint32_t width{};
  uint32_t height{};
  uint8_t componentCount{};
  std::array<int, 4> componentMapping{};
  uint8_t sampleDepth{};
  uint8_t storageDepth{};
  uint8_t bitShift{};

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return format.IsValid() && stride != 0 && width != 0 && height != 0 && componentCount != 0 &&
           componentCount <= 4 && sampleDepth != 0 && storageDepth >= sampleDepth;
  }
};

/*!\brief Neutral short-lived DMA-BUF export consumed by a future importer. */
struct ExternalImageDescriptor
{
  uint32_t width{};
  uint32_t height{};
  ExternalImageFormat sourceFormat;
  std::vector<ExternalImageObjectDescriptor> objects;
  std::vector<ExternalImageLayerDescriptor> layers;

  ExternalImageDescriptor() = default;
  ExternalImageDescriptor(const ExternalImageDescriptor&) = delete;
  ExternalImageDescriptor& operator=(const ExternalImageDescriptor&) = delete;
  ExternalImageDescriptor(ExternalImageDescriptor&&) noexcept = default;
  ExternalImageDescriptor& operator=(ExternalImageDescriptor&&) noexcept = default;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    if (width == 0 || height == 0 || !sourceFormat.IsValid() || objects.empty() || layers.empty())
      return false;

    for (const auto& object : objects)
    {
      if (!object.IsStructurallyValid())
        return false;
    }
    for (std::size_t index = 0; index < layers.size(); ++index)
    {
      const auto& layer = layers[index];
      if (!layer.IsStructurallyValid() || layer.planeIndex != index || layer.objectIndex >= objects.size())
        return false;
    }
    return true;
  }
};

} // namespace KODI::VIDEO::LIBPLACEBO

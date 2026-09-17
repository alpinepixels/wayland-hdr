#pragma once

#include <cstdint>
#include <functional>

struct TextureSourceInstanceIdentity
{
  std::uint64_t value{};
  [[nodiscard]] bool IsValid() const noexcept { return value != 0; }
  friend constexpr bool operator==(TextureSourceInstanceIdentity, TextureSourceInstanceIdentity) = default;
};

struct TextureSourceGeneration
{
  std::uint64_t value{};
  [[nodiscard]] bool IsValid() const noexcept { return value != 0; }
  friend constexpr bool operator==(TextureSourceGeneration, TextureSourceGeneration) = default;
};

struct GUITextureSourceIdentity
{
  TextureSourceInstanceIdentity instance;
  TextureSourceGeneration generation;
  [[nodiscard]] bool IsValid() const noexcept { return instance.IsValid() && generation.IsValid(); }
  friend constexpr bool operator==(const GUITextureSourceIdentity&, const GUITextureSourceIdentity&) = default;
};

[[nodiscard]] TextureSourceInstanceIdentity AllocateTextureSourceInstanceIdentity() noexcept;

template<>
struct std::hash<GUITextureSourceIdentity>
{
  size_t operator()(const GUITextureSourceIdentity& identity) const noexcept
  {
    return static_cast<size_t>(identity.instance.value ^
                               (identity.generation.value + UINT64_C(0x9e3779b97f4a7c15) +
                                (identity.instance.value << 6) + (identity.instance.value >> 2)));
  }
};

#pragma once

#include <array>

namespace KODI::RENDERING::VULKAN
{
inline constexpr std::array<float, 9> BT709_TO_BT2020_LINEAR{
    0.6274040F, 0.3292820F, 0.0433136F,
    0.0690970F, 0.9195400F, 0.0113620F,
    0.0163916F, 0.0880132F, 0.8955950F};

[[nodiscard]] inline std::array<float, 3> ConvertLinearBt709ToBt2020(
    const std::array<float, 3>& rgb) noexcept
{
  return {BT709_TO_BT2020_LINEAR[0] * rgb[0] + BT709_TO_BT2020_LINEAR[1] * rgb[1] +
              BT709_TO_BT2020_LINEAR[2] * rgb[2],
          BT709_TO_BT2020_LINEAR[3] * rgb[0] + BT709_TO_BT2020_LINEAR[4] * rgb[1] +
              BT709_TO_BT2020_LINEAR[5] * rgb[2],
          BT709_TO_BT2020_LINEAR[6] * rgb[0] + BT709_TO_BT2020_LINEAR[7] * rgb[1] +
              BT709_TO_BT2020_LINEAR[8] * rgb[2]};
}
} // namespace KODI::RENDERING::VULKAN

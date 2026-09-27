#pragma once

#include "cores/VideoPlayer/VideoOutputSemanticTypes.h"
#include "cores/VideoPlayer/VideoSignalEnvelope.h"

#include <array>
#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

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

[[nodiscard]] inline std::optional<float> ResolveGuiHdrWhiteScale(
    float guiReferenceWhiteNits) noexcept
{
  if (!std::isfinite(guiReferenceWhiteNits) || guiReferenceWhiteNits <= 0.0F)
    return std::nullopt;
  const float scale = KODI::VIDEO::HdrLinearWorkingScale::NitsToWorkingUnits(
      guiReferenceWhiteNits);
  return std::isfinite(scale) && scale > 0.0F ? std::optional<float>{scale} : std::nullopt;
}

[[nodiscard]] inline std::array<float, 3> MapLinearGuiBt709ToHdrWorking(
    const std::array<float, 3>& rgb, float guiReferenceWhiteNits) noexcept
{
  const auto scale = ResolveGuiHdrWhiteScale(guiReferenceWhiteNits);
  if (!scale)
    return {};
  return ConvertLinearBt709ToBt2020({rgb[0] * *scale, rgb[1] * *scale, rgb[2] * *scale});
}

[[nodiscard]] inline std::optional<KODI::VIDEO::LinearSignalEnvelope>
MapGuiSignalEnvelopeToHdrWorking(const KODI::VIDEO::LinearSignalEnvelope& source,
                                 float guiReferenceWhiteNits,
                                 uint64_t sourceTargetGeneration,
                                 uint64_t compositionGeneration) noexcept
{
  using namespace KODI::VIDEO;
  const GuiCompositionColorDomain linear709{GuiColorModel::RGB, GuiColorPrimaries::BT709,
                                             GuiColorTransfer::LINEAR,
                                             GuiColorDomainQualification::QUALIFIED};
  if (!source.IsAssociatedWith(sourceTargetGeneration) || source.domain != linear709 ||
      source.minimumLinearComponent < 0.0F ||
      source.sdrReferenceWhiteNits != HdrLinearWorkingScale::NITS_PER_UNIT ||
      compositionGeneration == 0)
    return std::nullopt;
  const auto scale = ResolveGuiHdrWhiteScale(guiReferenceWhiteNits);
  if (!scale)
    return std::nullopt;

  float minimum = std::numeric_limits<float>::infinity();
  float maximum = -std::numeric_limits<float>::infinity();
  for (size_t row = 0; row < 3; ++row)
  {
    float rowMinimum = 0.0F;
    float rowMaximum = 0.0F;
    for (size_t column = 0; column < 3; ++column)
    {
      const float coefficient = BT709_TO_BT2020_LINEAR[row * 3 + column] * *scale;
      const float first = coefficient * source.minimumLinearComponent;
      const float second = coefficient * source.maximumLinearComponent;
      rowMinimum += std::min(first, second);
      rowMaximum += std::max(first, second);
    }
    minimum = std::min(minimum, rowMinimum);
    maximum = std::max(maximum, rowMaximum);
  }
  if (!std::isfinite(minimum) || !std::isfinite(maximum))
    return std::nullopt;

  const GuiCompositionColorDomain linear2020{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                               GuiColorTransfer::LINEAR,
                                               GuiColorDomainQualification::QUALIFIED};
  return LinearSignalEnvelope::Proven(
      linear2020, minimum, maximum, HdrLinearWorkingScale::NITS_PER_UNIT,
      LinearSignalEnvelopeProvenance::PROVEN_BY_COMPOSITION, compositionGeneration);
}
} // namespace KODI::RENDERING::VULKAN

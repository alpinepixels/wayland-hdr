#include "VulkanOutputNumericalPolicy.h"

#include <algorithm>
#include <cmath>

namespace KODI::RENDERING::VULKAN
{
namespace
{
constexpr float ST2084_M1 = 2610.0F / 16384.0F;
constexpr float ST2084_M2 = (2523.0F / 4096.0F) * 128.0F;
constexpr float ST2084_C1 = 3424.0F / 4096.0F;
constexpr float ST2084_C2 = (2413.0F / 4096.0F) * 32.0F;
constexpr float ST2084_C3 = (2392.0F / 4096.0F) * 32.0F;
constexpr float ST2084_MAX_NITS = 10000.0F;
constexpr float SDR_BT1886_GAMMA = 2.4F;
constexpr float SDR_BT1886_NORMALIZED_BLACK = 0.001F;
constexpr float SDR_BT1886_NORMALIZED_WHITE = 1.0F;

bool IsPqContract(const VulkanOutputTransformContract& contract) noexcept
{
  return contract.IsValid() &&
         contract.inputMode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 &&
         contract.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
         contract.primaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
         contract.transfer == KODI::VIDEO::OutputColorTransfer::PQ &&
         contract.encoding == KODI::VIDEO::OutputEncoding::PQ_BT2020;
}
} // namespace

VulkanOutputTransferResult EvaluateVulkanOutputTransferReference(
    const VulkanOutputTransformContract& contract, float component) noexcept
{
  if (!contract.IsValid())
    return {VulkanOutputTransferStatus::INVALID_CONTRACT, 0.0F};
  if (contract.inputMode != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 ||
      contract.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::PQ ||
      contract.primaries != KODI::VIDEO::OutputColorPrimaries::BT2020 ||
      contract.transfer != KODI::VIDEO::OutputColorTransfer::PQ ||
      contract.encoding != KODI::VIDEO::OutputEncoding::PQ_BT2020)
    return {VulkanOutputTransferStatus::UNSUPPORTED_TRANSFER, 0.0F};
  if (!std::isfinite(component))
    return {VulkanOutputTransferStatus::NON_FINITE_INPUT, 0.0F};

  const float absoluteNits = std::max(component, 0.0F) * contract.sdrReferenceWhiteNits;
  if (!std::isfinite(absoluteNits) || absoluteNits > ST2084_MAX_NITS)
    return {VulkanOutputTransferStatus::OUT_OF_SIGNAL_DOMAIN, 0.0F};

  const float p = std::pow(absoluteNits / ST2084_MAX_NITS, ST2084_M1);
  const float encoded = std::pow((ST2084_C1 + ST2084_C2 * p) /
                                     (1.0F + ST2084_C3 * p),
                                 ST2084_M2);
  return {VulkanOutputTransferStatus::VALID, encoded};
}

VulkanOutputTransferResult EvaluateVulkanSdrBt1886InverseReference(
    const VulkanOutputTransformContract& contract, float component) noexcept
{
  if (!contract.IsValid())
    return {VulkanOutputTransferStatus::INVALID_CONTRACT, 0.0F};
  if (contract.inputMode != VulkanCompositionWorkingMode::SDR_LINEAR_BT709 ||
      contract.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR ||
      contract.primaries != KODI::VIDEO::OutputColorPrimaries::BT709 ||
      contract.transfer != KODI::VIDEO::OutputColorTransfer::SDR ||
      contract.encoding != KODI::VIDEO::OutputEncoding::SDR_BT709)
    return {VulkanOutputTransferStatus::UNSUPPORTED_TRANSFER, 0.0F};
  if (!std::isfinite(component))
    return {VulkanOutputTransferStatus::NON_FINITE_INPUT, 0.0F};

  const auto parameters = ResolveVulkanSdrBt1886Parameters(contract);
  if (!parameters)
    return {VulkanOutputTransferStatus::INVALID_CONTRACT, 0.0F};

  const float normalizedLinear = std::max(component, 0.0F);
  const float encoded =
      std::pow(normalizedLinear / parameters->a, 1.0F / SDR_BT1886_GAMMA) - parameters->b;
  return {VulkanOutputTransferStatus::VALID, std::clamp(encoded, 0.0F, 1.0F)};
}

std::optional<VulkanSdrBt1886Parameters> ResolveVulkanSdrBt1886Parameters(
    const VulkanOutputTransformContract& contract) noexcept
{
  if (!contract.IsValid() ||
      contract.inputMode != VulkanCompositionWorkingMode::SDR_LINEAR_BT709 ||
      contract.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR ||
      contract.primaries != KODI::VIDEO::OutputColorPrimaries::BT709 ||
      contract.transfer != KODI::VIDEO::OutputColorTransfer::SDR ||
      contract.encoding != KODI::VIDEO::OutputEncoding::SDR_BT709)
    return std::nullopt;

  const float lb = std::pow(SDR_BT1886_NORMALIZED_BLACK, 1.0F / SDR_BT1886_GAMMA);
  const float lw = std::pow(SDR_BT1886_NORMALIZED_WHITE, 1.0F / SDR_BT1886_GAMMA);
  const float span = lw - lb;
  if (!std::isfinite(span) || span <= 0.0F)
    return std::nullopt;

  const float a = std::pow(span, SDR_BT1886_GAMMA);
  const float b = lb / span;
  if (!std::isfinite(a) || a <= 0.0F || !std::isfinite(b))
    return std::nullopt;
  return VulkanSdrBt1886Parameters{SDR_BT1886_NORMALIZED_BLACK,
                                   SDR_BT1886_NORMALIZED_WHITE, a, b};
}

VulkanOutputRgbTransferResult EvaluateVulkanOutputRgbTransferReference(
    const VulkanOutputTransformContract& contract, const std::array<float, 3>& rgb) noexcept
{
  if (!IsPqContract(contract))
  {
    const auto status = contract.IsValid() ? VulkanOutputTransferStatus::UNSUPPORTED_TRANSFER
                                           : VulkanOutputTransferStatus::INVALID_CONTRACT;
    return {status, {}, 1.0F};
  }

  VulkanOutputRgbTransferResult result;
  for (size_t i = 0; i < rgb.size(); ++i)
  {
    const auto component = EvaluateVulkanOutputTransferReference(contract, rgb[i]);
    if (!component.IsValid())
    {
      result.status = component.status;
      return result;
    }
    result.rgb[i] = component.value;
  }
  result.status = VulkanOutputTransferStatus::VALID;
  result.alpha = 1.0F;
  return result;
}

VulkanRgbOutputRangeResult EvaluateVulkanRgbOutputRangeReference(
    double encoded, KODI::VIDEO::OutputColorRange range, uint8_t channelDepth) noexcept
{
  if (!std::isfinite(encoded))
    return {VulkanRgbOutputRangeStatus::NON_FINITE_INPUT, 0.0};
  if (encoded < 0.0 || encoded > 1.0)
    return {VulkanRgbOutputRangeStatus::OUT_OF_SIGNAL_DOMAIN, 0.0};
  if (channelDepth != 8 && channelDepth != 10)
    return {VulkanRgbOutputRangeStatus::UNSUPPORTED_BIT_DEPTH, 0.0};

  if (range == KODI::VIDEO::OutputColorRange::FULL)
    return {VulkanRgbOutputRangeStatus::VALID, encoded};
  if (range != KODI::VIDEO::OutputColorRange::LIMITED)
    return {VulkanRgbOutputRangeStatus::INVALID_RANGE, 0.0};

  const double codeMax = channelDepth == 8 ? 255.0 : 1023.0;
  const double blackCode = channelDepth == 8 ? 16.0 : 64.0;
  const double whiteCode = channelDepth == 8 ? 235.0 : 940.0;
  return {VulkanRgbOutputRangeStatus::VALID,
          blackCode / codeMax + encoded * ((whiteCode - blackCode) / codeMax)};
}

double EvaluateVulkanSdrOutputDitherReference(uint32_t x, uint32_t y) noexcept
{
  // A fixed 2x2 phase indexed as [y & 1][x & 1]:
  //
  //   -1/2   0
  //    1/4 -1/4
  //
  // Each entry is multiplied by one destination LSB (1/255). The pattern has
  // zero mean, period two in both axes, and no temporal or frame-state input.
  constexpr std::array<double, 4> phases{-0.5, 0.0, 0.25, -0.25};
  return phases[((y & 1U) << 1U) | (x & 1U)] / 255.0;
}

VulkanSdrOutputReferenceResult EvaluateVulkanSdrOutputReference(
    const VulkanOutputTransformContract& contract, double linear, uint32_t x, uint32_t y) noexcept
{
  if (!contract.IsValid())
    return {VulkanOutputTransferStatus::INVALID_CONTRACT, 0.0};
  if (contract.inputMode != VulkanCompositionWorkingMode::SDR_LINEAR_BT709 ||
      contract.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR ||
      contract.primaries != KODI::VIDEO::OutputColorPrimaries::BT709 ||
      contract.transfer != KODI::VIDEO::OutputColorTransfer::SDR ||
      contract.encoding != KODI::VIDEO::OutputEncoding::SDR_BT709 ||
      contract.channelDepth != 8)
    return {VulkanOutputTransferStatus::UNSUPPORTED_TRANSFER, 0.0};
  if (!std::isfinite(linear))
    return {VulkanOutputTransferStatus::NON_FINITE_INPUT, 0.0};

  const auto encoded = EvaluateVulkanSdrBt1886InverseReference(
      contract, static_cast<float>(std::clamp(linear, 0.0, 1.0)));
  if (!encoded.IsValid())
    return {encoded.status, 0.0};
  const auto ranged = EvaluateVulkanRgbOutputRangeReference(
      static_cast<double>(encoded.value), contract.range, contract.channelDepth);
  if (!ranged.IsValid())
    return {ranged.status == VulkanRgbOutputRangeStatus::NON_FINITE_INPUT
                ? VulkanOutputTransferStatus::NON_FINITE_INPUT
                : ranged.status == VulkanRgbOutputRangeStatus::OUT_OF_SIGNAL_DOMAIN
                      ? VulkanOutputTransferStatus::OUT_OF_SIGNAL_DOMAIN
                      : ranged.status == VulkanRgbOutputRangeStatus::INVALID_RANGE
                            ? VulkanOutputTransferStatus::INVALID_RANGE
                            : VulkanOutputTransferStatus::UNSUPPORTED_TRANSFER,
            0.0};

  // This clamp contains only the explicitly dithered pre-UNORM value. It is
  // not source/envelope containment and is reached only after admission and
  // transfer/range validation have succeeded.
  const double dithered = ranged.value + EvaluateVulkanSdrOutputDitherReference(x, y);
  const double low = contract.range == KODI::VIDEO::OutputColorRange::LIMITED ? 16.0 / 255.0 : 0.0;
  const double high = contract.range == KODI::VIDEO::OutputColorRange::LIMITED ? 235.0 / 255.0 : 1.0;
  return {VulkanOutputTransferStatus::VALID, std::clamp(dithered, low, high)};
}
} // namespace KODI::RENDERING::VULKAN

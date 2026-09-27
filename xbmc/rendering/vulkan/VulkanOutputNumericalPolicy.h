#pragma once

#include "VulkanOutputTransformContract.h"
#include "cores/VideoPlayer/VideoSignalEnvelope.h"

#include <array>
#include <cstdint>
#include <optional>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanOutputTransferStatus
{
  VALID,
  INVALID_CONTRACT,
  INVALID_RANGE,
  UNSUPPORTED_TRANSFER,
  NON_FINITE_INPUT,
  OUT_OF_SIGNAL_DOMAIN,
};

struct VulkanOutputTransferResult
{
  VulkanOutputTransferStatus status{VulkanOutputTransferStatus::INVALID_CONTRACT};
  float value{};
  [[nodiscard]] bool IsValid() const noexcept { return status == VulkanOutputTransferStatus::VALID; }
};

struct VulkanOutputRgbTransferResult
{
  VulkanOutputTransferStatus status{VulkanOutputTransferStatus::INVALID_CONTRACT};
  std::array<float, 3> rgb{};
  float alpha{1.0F};
  [[nodiscard]] bool IsValid() const noexcept { return status == VulkanOutputTransferStatus::VALID; }
};

enum class VulkanRgbOutputRangeStatus
{
  VALID,
  INVALID_RANGE,
  UNSUPPORTED_BIT_DEPTH,
  NON_FINITE_INPUT,
  OUT_OF_SIGNAL_DOMAIN,
};

struct VulkanRgbOutputRangeResult
{
  VulkanRgbOutputRangeStatus status{VulkanRgbOutputRangeStatus::INVALID_RANGE};
  double value{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return status == VulkanRgbOutputRangeStatus::VALID;
  }
};

struct VulkanSdrOutputReferenceResult
{
  VulkanOutputTransferStatus status{VulkanOutputTransferStatus::INVALID_CONTRACT};
  double value{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return status == VulkanOutputTransferStatus::VALID;
  }
};

struct VulkanSdrBt1886Parameters
{
  float normalizedBlack{};
  float normalizedWhite{};
  float a{};
  float b{};
};

struct VulkanPqOetfConstants
{
  float nitsPerWorkingUnit{203.0F};
  float maximumNits{10000.0F};
  float m1{2610.0F / 16384.0F};
  float m2{(2523.0F / 4096.0F) * 128.0F};
  float c1{3424.0F / 4096.0F};
  float c2{(2413.0F / 4096.0F) * 32.0F};
  float c3{(2392.0F / 4096.0F) * 32.0F};
};

struct VulkanPqOutputSignalEnvelope
{
  float minimumNormalizedCode{};
  float maximumNormalizedCode{};
  float minimumAbsoluteNits{};
  float maximumAbsoluteNits{};
  uint64_t targetGeneration{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return std::isfinite(minimumNormalizedCode) && std::isfinite(maximumNormalizedCode) &&
           minimumNormalizedCode >= 0.0F && maximumNormalizedCode <= 1.0F &&
           minimumNormalizedCode <= maximumNormalizedCode && std::isfinite(minimumAbsoluteNits) &&
           std::isfinite(maximumAbsoluteNits) && minimumAbsoluteNits >= 0.0F &&
           maximumAbsoluteNits <= 10000.0F && minimumAbsoluteNits <= maximumAbsoluteNits &&
           targetGeneration != 0;
  }
};

enum class VulkanPqEnvelopeQualificationStatus
{
  VALID,
  UNKNOWN,
  INVALID_ENVELOPE,
  STALE_GENERATION,
  UNSUPPORTED_DOMAIN,
  OUT_OF_SIGNAL_DOMAIN,
};

struct VulkanPqEnvelopeQualificationResult
{
  VulkanPqEnvelopeQualificationStatus status{
      VulkanPqEnvelopeQualificationStatus::INVALID_ENVELOPE};
  VulkanPqOutputSignalEnvelope outputEnvelope;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return status == VulkanPqEnvelopeQualificationStatus::VALID && outputEnvelope.IsValid();
  }
};

[[nodiscard]] constexpr VulkanPqOetfConstants GetVulkanPqOetfConstants() noexcept
{
  return {KODI::VIDEO::HdrLinearWorkingScale::NITS_PER_UNIT, 10000.0F,
          2610.0F / 16384.0F, (2523.0F / 4096.0F) * 128.0F, 3424.0F / 4096.0F,
          (2413.0F / 4096.0F) * 32.0F, (2392.0F / 4096.0F) * 32.0F};
}

[[nodiscard]] VulkanOutputTransferResult EvaluateVulkanOutputTransferReference(
    const VulkanOutputTransformContract& contract, float component) noexcept;
[[nodiscard]] VulkanOutputTransferResult EvaluateVulkanSdrBt1886InverseReference(
    const VulkanOutputTransformContract& contract, float component) noexcept;
[[nodiscard]] std::optional<VulkanSdrBt1886Parameters> ResolveVulkanSdrBt1886Parameters(
    const VulkanOutputTransformContract& contract) noexcept;
[[nodiscard]] VulkanOutputRgbTransferResult EvaluateVulkanOutputRgbTransferReference(
    const VulkanOutputTransformContract& contract, const std::array<float, 3>& rgb) noexcept;
[[nodiscard]] VulkanPqEnvelopeQualificationResult QualifyVulkanPqInputEnvelope(
    const VulkanOutputTransformContract& contract,
    const KODI::VIDEO::LinearSignalEnvelope& inputEnvelope,
    uint64_t inputTargetGeneration,
    uint64_t outputTargetGeneration) noexcept;
[[nodiscard]] VulkanRgbOutputRangeResult EvaluateVulkanRgbOutputRangeReference(
    double encoded, KODI::VIDEO::OutputColorRange range, uint8_t channelDepth) noexcept;
[[nodiscard]] double EvaluateVulkanSdrOutputDitherReference(uint32_t x,
                                                            uint32_t y) noexcept;
[[nodiscard]] VulkanSdrOutputReferenceResult EvaluateVulkanSdrOutputReference(
    const VulkanOutputTransformContract& contract,
    double linear,
    uint32_t x,
    uint32_t y) noexcept;
} // namespace KODI::RENDERING::VULKAN

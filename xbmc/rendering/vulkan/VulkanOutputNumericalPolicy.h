#pragma once

#include "VulkanOutputTransformContract.h"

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

[[nodiscard]] VulkanOutputTransferResult EvaluateVulkanOutputTransferReference(
    const VulkanOutputTransformContract& contract, float component) noexcept;
[[nodiscard]] VulkanOutputTransferResult EvaluateVulkanSdrBt1886InverseReference(
    const VulkanOutputTransformContract& contract, float component) noexcept;
[[nodiscard]] std::optional<VulkanSdrBt1886Parameters> ResolveVulkanSdrBt1886Parameters(
    const VulkanOutputTransformContract& contract) noexcept;
[[nodiscard]] VulkanOutputRgbTransferResult EvaluateVulkanOutputRgbTransferReference(
    const VulkanOutputTransformContract& contract, const std::array<float, 3>& rgb) noexcept;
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

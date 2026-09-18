#pragma once

#include "VulkanOutputTransformContract.h"

#include <array>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanOutputTransferStatus
{
  VALID,
  INVALID_CONTRACT,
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

[[nodiscard]] VulkanOutputTransferResult EvaluateVulkanOutputTransferReference(
    const VulkanOutputTransformContract& contract, float component) noexcept;
[[nodiscard]] VulkanOutputTransferResult EvaluateVulkanSdrBt1886InverseReference(
    const VulkanOutputTransformContract& contract, float component) noexcept;
[[nodiscard]] VulkanOutputRgbTransferResult EvaluateVulkanOutputRgbTransferReference(
    const VulkanOutputTransformContract& contract, const std::array<float, 3>& rgb) noexcept;
[[nodiscard]] VulkanRgbOutputRangeResult EvaluateVulkanRgbOutputRangeReference(
    double encoded, KODI::VIDEO::OutputColorRange range, uint8_t channelDepth) noexcept;
} // namespace KODI::RENDERING::VULKAN

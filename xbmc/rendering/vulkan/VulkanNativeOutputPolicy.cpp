/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VulkanNativeOutputPolicy.h"

#include <atomic>
#include <limits>

namespace KODI::RENDERING::VULKAN
{
namespace
{
uint64_t AllocateAuthorityIdentity() noexcept
{
  static std::atomic<uint64_t> next{1};
  uint64_t value = next.load(std::memory_order_relaxed);
  while (value != 0)
  {
    const uint64_t successor = value == std::numeric_limits<uint64_t>::max() ? 0 : value + 1;
    if (next.compare_exchange_weak(value, successor, std::memory_order_relaxed))
      return value;
  }
  return 0;
}

bool IsSupportedPolicy(KODI::VIDEO::OutputSurfaceEncoding encoding) noexcept
{
  return encoding == KODI::VIDEO::OutputSurfaceEncoding::SDR ||
         encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ;
}

bool IsSupportedOutputPrimaries(KODI::VIDEO::OutputColorPrimaries primaries) noexcept
{
  return primaries == KODI::VIDEO::OutputColorPrimaries::BT709 ||
         primaries == KODI::VIDEO::OutputColorPrimaries::BT2020;
}
} // namespace

bool VulkanNativeOutputPolicySnapshot::IsValid() const noexcept
{
  return owner == VulkanNativeOutputPolicyOwner::SYSTEM_NEUTRAL && authorityIdentity != 0 &&
         generation != 0 && IsSupportedPolicy(encoding) &&
         IsSupportedOutputPrimaries(outputPrimaries);
}

std::optional<KODI::VIDEO::OutputRealizationIntent>
VulkanNativeOutputPolicySnapshot::MakeRealizationIntent(
    std::optional<float> referenceWhiteNits) const noexcept
{
  using namespace KODI::VIDEO;
  if (!IsValid())
    return std::nullopt;

  OutputRealizationIntent intent;
  intent.policy = {authorityIdentity, generation};
  intent.outputPrimaries = outputPrimaries;
  intent.referenceWhiteNits = referenceWhiteNits;
  switch (encoding)
  {
    case OutputSurfaceEncoding::SDR:
      intent.transfer = OutputColorTransfer::SDR;
      break;
    case OutputSurfaceEncoding::PQ:
      intent.transfer = OutputColorTransfer::PQ;
      break;
    case OutputSurfaceEncoding::HLG:
      return std::nullopt;
  }
  return intent.IsValid() ? std::optional<OutputRealizationIntent>{intent} : std::nullopt;
}

VulkanNativeOutputPolicyAuthority::VulkanNativeOutputPolicyAuthority() noexcept
  : m_authorityIdentity{AllocateAuthorityIdentity()}
{
}

VulkanNativeOutputPolicySnapshot VulkanNativeOutputPolicyAuthority::Current() const noexcept
{
  return {VulkanNativeOutputPolicyOwner::SYSTEM_NEUTRAL, m_authorityIdentity, m_generation,
          m_encoding, m_outputPrimaries};
}

VulkanNativeOutputPolicyRequestResult VulkanNativeOutputPolicyAuthority::RequestSystemNeutral(
    KODI::VIDEO::OutputSurfaceEncoding encoding,
    KODI::VIDEO::OutputColorPrimaries outputPrimaries) noexcept
{
  if (m_authorityIdentity == 0)
    return {VulkanNativeOutputPolicyRequestStatus::AUTHORITY_UNAVAILABLE, {}};
  if (!IsSupportedPolicy(encoding))
    return {VulkanNativeOutputPolicyRequestStatus::UNSUPPORTED_POLICY, Current()};
  if (!IsSupportedOutputPrimaries(outputPrimaries))
    return {VulkanNativeOutputPolicyRequestStatus::UNSUPPORTED_POLICY, Current()};
  if (encoding == m_encoding && outputPrimaries == m_outputPrimaries)
    return {VulkanNativeOutputPolicyRequestStatus::UNCHANGED, Current()};
  if (m_generation == std::numeric_limits<uint64_t>::max())
    return {VulkanNativeOutputPolicyRequestStatus::GENERATION_EXHAUSTED, Current()};

  m_encoding = encoding;
  m_outputPrimaries = outputPrimaries;
  ++m_generation;
  return {VulkanNativeOutputPolicyRequestStatus::ACCEPTED, Current()};
}

bool VulkanNativeOutputPolicyAuthority::IsCurrent(
    const VulkanNativeOutputPolicySnapshot& snapshot) const noexcept
{
  return snapshot.IsValid() && snapshot == Current();
}

} // namespace KODI::RENDERING::VULKAN

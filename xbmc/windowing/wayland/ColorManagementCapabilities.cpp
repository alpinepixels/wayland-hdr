/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "ColorManagementCapabilities.h"

#include <limits>

namespace KODI::WINDOWING::WAYLAND
{
namespace
{
bool IsKnownStatus(WaylandColorCapabilityStatus status)
{
  return status == WaylandColorCapabilityStatus::UNAVAILABLE ||
         status == WaylandColorCapabilityStatus::INCOMPLETE ||
         status == WaylandColorCapabilityStatus::AVAILABLE;
}

bool HasSameSemantics(const WaylandColorCapabilitySnapshot& left,
                      const WaylandColorCapabilitySnapshot& right)
{
  return left.status == right.status && left.supportsSdrTransfer == right.supportsSdrTransfer &&
         left.supportsPqTransfer == right.supportsPqTransfer &&
         left.advertisesHlgTransfer == right.advertisesHlgTransfer &&
         left.supportsBt709Primaries == right.supportsBt709Primaries &&
         left.supportsBt2020Primaries == right.supportsBt2020Primaries &&
         left.supportsParametricImageDescription == right.supportsParametricImageDescription &&
         left.supportsMasteringDisplayPrimaries == right.supportsMasteringDisplayPrimaries &&
         left.supportsMasteringLuminance == right.supportsMasteringLuminance &&
         left.supportsMaxCll == right.supportsMaxCll &&
         left.supportsMaxFall == right.supportsMaxFall &&
         left.supportsPerceptualRenderingIntent == right.supportsPerceptualRenderingIntent &&
         left.supportsLinearTransfer == right.supportsLinearTransfer &&
         left.supportsSetLuminances == right.supportsSetLuminances;
}

bool HasAnySupport(const WaylandColorCapabilitySnapshot& snapshot)
{
  return snapshot.supportsSdrTransfer || snapshot.supportsPqTransfer ||
         snapshot.advertisesHlgTransfer || snapshot.supportsBt709Primaries ||
         snapshot.supportsBt2020Primaries || snapshot.supportsParametricImageDescription ||
         snapshot.supportsMasteringDisplayPrimaries || snapshot.supportsMasteringLuminance ||
         snapshot.supportsMaxCll || snapshot.supportsMaxFall ||
         snapshot.supportsPerceptualRenderingIntent || snapshot.supportsLinearTransfer ||
         snapshot.supportsSetLuminances;
}
} // namespace

bool WaylandColorCapabilitySnapshot::IsStructurallyValid() const
{
  return generation != 0 && IsKnownStatus(status) &&
         (status != WaylandColorCapabilityStatus::UNAVAILABLE || !HasAnySupport(*this));
}

CWaylandColorCapabilityState::CWaylandColorCapabilityState()
{
  m_snapshot.generation = 1;
}

WaylandColorCapabilityUpdateStatus CWaylandColorCapabilityState::PublishLocked(
    const WaylandColorCapabilitySnapshot& candidate)
{
  if (m_snapshot.generation == 0 || !candidate.IsStructurallyValid())
    return WaylandColorCapabilityUpdateStatus::INVALID_STATE;
  if (HasSameSemantics(candidate, m_snapshot))
    return WaylandColorCapabilityUpdateStatus::UNCHANGED;
  if (m_snapshot.generation == std::numeric_limits<uint64_t>::max())
    return WaylandColorCapabilityUpdateStatus::GENERATION_EXHAUSTED;

  m_snapshot = candidate;
  m_snapshot.generation++;
  return WaylandColorCapabilityUpdateStatus::UPDATED;
}

void CWaylandColorCapabilityState::RecordResultLocked(WaylandColorCapabilityUpdateStatus status)
{
  m_lastUpdateStatus = status;
  if (status == WaylandColorCapabilityUpdateStatus::GENERATION_EXHAUSTED)
  {
    m_publicationStatus = WaylandColorCapabilityPublicationStatus::TERMINAL_FAULT;
    m_terminalFaultStatus = status;
  }
}

WaylandColorCapabilityUpdateStatus CWaylandColorCapabilityState::ValidateBindingLocked(
    uint64_t bindingGeneration)
{
  if (bindingGeneration == 0 || bindingGeneration != m_activeBindingGeneration)
    return WaylandColorCapabilityUpdateStatus::STALE_BINDING;
  if (m_publicationStatus == WaylandColorCapabilityPublicationStatus::TERMINAL_FAULT)
    return WaylandColorCapabilityUpdateStatus::INVALID_STATE;
  return WaylandColorCapabilityUpdateStatus::UNCHANGED;
}

WaylandColorCapabilityBindingResult CWaylandColorCapabilityState::BeginDiscovery(
    uint32_t globalName)
{
  std::unique_lock lock(m_mutex);
  if (globalName == 0)
  {
    RecordResultLocked(WaylandColorCapabilityUpdateStatus::INVALID_STATE);
    return {WaylandColorCapabilityUpdateStatus::INVALID_STATE, 0};
  }
  if (m_lastBindingGeneration == std::numeric_limits<uint64_t>::max())
  {
    RecordResultLocked(WaylandColorCapabilityUpdateStatus::GENERATION_EXHAUSTED);
    return {WaylandColorCapabilityUpdateStatus::GENERATION_EXHAUSTED, 0};
  }

  const uint64_t candidateBindingGeneration = m_lastBindingGeneration + 1;
  WaylandColorCapabilitySnapshot candidate;
  candidate.status = WaylandColorCapabilityStatus::INCOMPLETE;
  candidate.generation = m_snapshot.generation;
  const auto status = PublishLocked(candidate);
  RecordResultLocked(status);
  if (status != WaylandColorCapabilityUpdateStatus::UPDATED &&
      status != WaylandColorCapabilityUpdateStatus::UNCHANGED)
    return {status, 0};

  m_lastBindingGeneration = candidateBindingGeneration;
  m_activeGlobalName = globalName;
  m_activeBindingGeneration = candidateBindingGeneration;
  m_publicationStatus = WaylandColorCapabilityPublicationStatus::TRUSTED;
  m_terminalFaultStatus = WaylandColorCapabilityUpdateStatus::UNCHANGED;
  return {status, candidateBindingGeneration};
}

WaylandColorCapabilityUpdateStatus CWaylandColorCapabilityState::AdvertiseFeature(
    uint64_t bindingGeneration, WaylandColorCapabilityFeature feature)
{
  std::unique_lock lock(m_mutex);
  const auto bindingStatus = ValidateBindingLocked(bindingGeneration);
  if (bindingStatus != WaylandColorCapabilityUpdateStatus::UNCHANGED)
  {
    RecordResultLocked(bindingStatus);
    return bindingStatus;
  }
  if (m_snapshot.status != WaylandColorCapabilityStatus::INCOMPLETE)
  {
    RecordResultLocked(WaylandColorCapabilityUpdateStatus::INVALID_STATE);
    return WaylandColorCapabilityUpdateStatus::INVALID_STATE;
  }

  auto candidate = m_snapshot;
  switch (feature)
  {
    case WaylandColorCapabilityFeature::PARAMETRIC_IMAGE_DESCRIPTION:
      candidate.supportsParametricImageDescription = true;
      // MaxCLL and MaxFALL are unconditional optional requests on the v1 parametric creator.
      candidate.supportsMaxCll = true;
      candidate.supportsMaxFall = true;
      break;
    case WaylandColorCapabilityFeature::MASTERING_DISPLAY_METADATA:
      // The protocol advertises one feature for both mastering primaries and luminance requests.
      candidate.supportsMasteringDisplayPrimaries = true;
      candidate.supportsMasteringLuminance = true;
      break;
    case WaylandColorCapabilityFeature::SET_LUMINANCES:
      candidate.supportsSetLuminances = true;
      break;
    case WaylandColorCapabilityFeature::EXTENDED_TARGET_VOLUME:
    case WaylandColorCapabilityFeature::OTHER:
      break;
    default:
      RecordResultLocked(WaylandColorCapabilityUpdateStatus::INVALID_STATE);
      return WaylandColorCapabilityUpdateStatus::INVALID_STATE;
  }
  const auto status = PublishLocked(candidate);
  RecordResultLocked(status);
  return status;
}

WaylandColorCapabilityUpdateStatus CWaylandColorCapabilityState::AdvertiseTransfer(
    uint64_t bindingGeneration, WaylandColorCapabilityTransfer transfer)
{
  std::unique_lock lock(m_mutex);
  const auto bindingStatus = ValidateBindingLocked(bindingGeneration);
  if (bindingStatus != WaylandColorCapabilityUpdateStatus::UNCHANGED)
  {
    RecordResultLocked(bindingStatus);
    return bindingStatus;
  }
  if (m_snapshot.status != WaylandColorCapabilityStatus::INCOMPLETE)
  {
    RecordResultLocked(WaylandColorCapabilityUpdateStatus::INVALID_STATE);
    return WaylandColorCapabilityUpdateStatus::INVALID_STATE;
  }

  auto candidate = m_snapshot;
  switch (transfer)
  {
    case WaylandColorCapabilityTransfer::SDR:
      candidate.supportsSdrTransfer = true;
      break;
    case WaylandColorCapabilityTransfer::PQ:
      candidate.supportsPqTransfer = true;
      break;
    case WaylandColorCapabilityTransfer::HLG:
      candidate.advertisesHlgTransfer = true;
      break;
    case WaylandColorCapabilityTransfer::LINEAR:
      candidate.supportsLinearTransfer = true;
      break;
    case WaylandColorCapabilityTransfer::OTHER:
      break;
    default:
      RecordResultLocked(WaylandColorCapabilityUpdateStatus::INVALID_STATE);
      return WaylandColorCapabilityUpdateStatus::INVALID_STATE;
  }
  const auto status = PublishLocked(candidate);
  RecordResultLocked(status);
  return status;
}

WaylandColorCapabilityUpdateStatus CWaylandColorCapabilityState::AdvertisePrimaries(
    uint64_t bindingGeneration, WaylandColorCapabilityPrimaries primaries)
{
  std::unique_lock lock(m_mutex);
  const auto bindingStatus = ValidateBindingLocked(bindingGeneration);
  if (bindingStatus != WaylandColorCapabilityUpdateStatus::UNCHANGED)
  {
    RecordResultLocked(bindingStatus);
    return bindingStatus;
  }
  if (m_snapshot.status != WaylandColorCapabilityStatus::INCOMPLETE)
  {
    RecordResultLocked(WaylandColorCapabilityUpdateStatus::INVALID_STATE);
    return WaylandColorCapabilityUpdateStatus::INVALID_STATE;
  }

  auto candidate = m_snapshot;
  switch (primaries)
  {
    case WaylandColorCapabilityPrimaries::BT709:
      candidate.supportsBt709Primaries = true;
      break;
    case WaylandColorCapabilityPrimaries::BT2020:
      candidate.supportsBt2020Primaries = true;
      break;
    case WaylandColorCapabilityPrimaries::OTHER:
      break;
    default:
      RecordResultLocked(WaylandColorCapabilityUpdateStatus::INVALID_STATE);
      return WaylandColorCapabilityUpdateStatus::INVALID_STATE;
  }
  const auto status = PublishLocked(candidate);
  RecordResultLocked(status);
  return status;
}

WaylandColorCapabilityUpdateStatus
CWaylandColorCapabilityState::AdvertisePerceptualRenderingIntent(uint64_t bindingGeneration)
{
  std::unique_lock lock(m_mutex);
  const auto bindingStatus = ValidateBindingLocked(bindingGeneration);
  if (bindingStatus != WaylandColorCapabilityUpdateStatus::UNCHANGED)
  {
    RecordResultLocked(bindingStatus);
    return bindingStatus;
  }
  if (m_snapshot.status != WaylandColorCapabilityStatus::INCOMPLETE)
  {
    RecordResultLocked(WaylandColorCapabilityUpdateStatus::INVALID_STATE);
    return WaylandColorCapabilityUpdateStatus::INVALID_STATE;
  }

  auto candidate = m_snapshot;
  candidate.supportsPerceptualRenderingIntent = true;
  const auto status = PublishLocked(candidate);
  RecordResultLocked(status);
  return status;
}

WaylandColorCapabilityUpdateStatus CWaylandColorCapabilityState::CompleteDiscovery(
    uint64_t bindingGeneration)
{
  std::unique_lock lock(m_mutex);
  const auto bindingStatus = ValidateBindingLocked(bindingGeneration);
  if (bindingStatus != WaylandColorCapabilityUpdateStatus::UNCHANGED)
  {
    RecordResultLocked(bindingStatus);
    return bindingStatus;
  }
  if (m_snapshot.status != WaylandColorCapabilityStatus::INCOMPLETE)
  {
    RecordResultLocked(WaylandColorCapabilityUpdateStatus::INVALID_STATE);
    return WaylandColorCapabilityUpdateStatus::INVALID_STATE;
  }

  auto candidate = m_snapshot;
  candidate.status = WaylandColorCapabilityStatus::AVAILABLE;
  const auto status = PublishLocked(candidate);
  RecordResultLocked(status);
  return status;
}

WaylandColorCapabilityUpdateStatus CWaylandColorCapabilityState::ResetUnavailable(
    uint32_t globalName, uint64_t bindingGeneration)
{
  std::unique_lock lock(m_mutex);
  if (globalName == 0 || globalName != m_activeGlobalName)
  {
    RecordResultLocked(WaylandColorCapabilityUpdateStatus::UNRELATED_GLOBAL);
    return WaylandColorCapabilityUpdateStatus::UNRELATED_GLOBAL;
  }
  if (bindingGeneration == 0 || bindingGeneration != m_activeBindingGeneration)
  {
    RecordResultLocked(WaylandColorCapabilityUpdateStatus::STALE_BINDING);
    return WaylandColorCapabilityUpdateStatus::STALE_BINDING;
  }
  if (m_publicationStatus == WaylandColorCapabilityPublicationStatus::TERMINAL_FAULT)
  {
    RecordResultLocked(WaylandColorCapabilityUpdateStatus::INVALID_STATE);
    return WaylandColorCapabilityUpdateStatus::INVALID_STATE;
  }
  WaylandColorCapabilitySnapshot candidate;
  candidate.generation = m_snapshot.generation;
  const auto status = PublishLocked(candidate);
  RecordResultLocked(status);
  if (status == WaylandColorCapabilityUpdateStatus::UPDATED ||
      status == WaylandColorCapabilityUpdateStatus::UNCHANGED)
  {
    m_activeGlobalName = 0;
    m_activeBindingGeneration = 0;
  }
  return status;
}

WaylandColorCapabilityUpdateStatus CWaylandColorCapabilityState::ValidateBinding(
    uint64_t bindingGeneration)
{
  std::unique_lock lock(m_mutex);
  const auto status = ValidateBindingLocked(bindingGeneration);
  RecordResultLocked(status);
  return status;
}

WaylandColorCapabilitySnapshot CWaylandColorCapabilityState::GetSnapshot() const
{
  std::unique_lock lock(m_mutex);
  return m_snapshot;
}

WaylandColorCapabilityPublication CWaylandColorCapabilityState::GetPublication() const
{
  std::unique_lock lock(m_mutex);
  return {m_snapshot,         m_publicationStatus,      m_lastUpdateStatus, m_terminalFaultStatus,
          m_activeGlobalName, m_activeBindingGeneration};
}

void CWaylandColorCapabilityState::SetGenerationForTest(uint64_t generation)
{
  std::unique_lock lock(m_mutex);
  m_snapshot.generation = generation;
}

void CWaylandColorCapabilityState::SetBindingGenerationForTest(uint64_t generation)
{
  std::unique_lock lock(m_mutex);
  m_lastBindingGeneration = generation;
}

bool CWaylandColorCapabilityCallbackState::IsAccepted(WaylandColorCapabilityUpdateStatus status)
{
  return status == WaylandColorCapabilityUpdateStatus::UPDATED ||
         status == WaylandColorCapabilityUpdateStatus::UNCHANGED;
}

bool CWaylandColorCapabilityCallbackState::IsBitSupported(uint32_t bits, uint32_t value)
{
  return value < 32 && (bits & (1U << value)) != 0;
}

void CWaylandColorCapabilityCallbackState::SetBit(uint32_t& bits, uint32_t value)
{
  if (value < 32)
    bits |= 1U << value;
}

WaylandColorCapabilityBindingResult CWaylandColorCapabilityCallbackState::BeginDiscovery(
    uint32_t globalName)
{
  std::unique_lock lock(m_mutex);
  const auto result = m_capabilityState.BeginDiscovery(globalName);
  if (result.bindingGeneration != 0)
    m_intents = m_features = m_transfers = m_primaries = 0;
  return result;
}

WaylandColorCapabilityUpdateStatus CWaylandColorCapabilityCallbackState::HandleIntent(
    uint64_t bindingGeneration, uint32_t intent, uint32_t perceptualIntentValue)
{
  std::unique_lock lock(m_mutex);
  const auto status = intent == perceptualIntentValue
                          ? m_capabilityState.AdvertisePerceptualRenderingIntent(
                                bindingGeneration)
                          : m_capabilityState.ValidateBinding(bindingGeneration);
  if (IsAccepted(status))
    SetBit(m_intents, intent);
  return status;
}

WaylandColorCapabilityUpdateStatus CWaylandColorCapabilityCallbackState::HandleFeature(
    uint64_t bindingGeneration, WaylandColorCapabilityFeature feature, uint32_t protocolFeature)
{
  std::unique_lock lock(m_mutex);
  const auto status = m_capabilityState.AdvertiseFeature(bindingGeneration, feature);
  if (IsAccepted(status))
    SetBit(m_features, protocolFeature);
  return status;
}

WaylandColorCapabilityUpdateStatus CWaylandColorCapabilityCallbackState::HandleTransfer(
    uint64_t bindingGeneration, WaylandColorCapabilityTransfer transfer, uint32_t protocolTransfer)
{
  std::unique_lock lock(m_mutex);
  const auto status = m_capabilityState.AdvertiseTransfer(bindingGeneration, transfer);
  if (IsAccepted(status))
    SetBit(m_transfers, protocolTransfer);
  return status;
}

WaylandColorCapabilityUpdateStatus CWaylandColorCapabilityCallbackState::HandlePrimaries(
    uint64_t bindingGeneration,
    WaylandColorCapabilityPrimaries primaries,
    uint32_t protocolPrimaries)
{
  std::unique_lock lock(m_mutex);
  const auto status = m_capabilityState.AdvertisePrimaries(bindingGeneration, primaries);
  if (IsAccepted(status))
    SetBit(m_primaries, protocolPrimaries);
  return status;
}

WaylandColorCapabilityUpdateStatus CWaylandColorCapabilityCallbackState::HandleDone(
    uint64_t bindingGeneration)
{
  std::unique_lock lock(m_mutex);
  return m_capabilityState.CompleteDiscovery(bindingGeneration);
}

WaylandColorCapabilityUpdateStatus CWaylandColorCapabilityCallbackState::RemoveBinding(
    uint32_t globalName, uint64_t bindingGeneration)
{
  std::unique_lock lock(m_mutex);
  const auto status = m_capabilityState.ResetUnavailable(globalName, bindingGeneration);
  if (IsAccepted(status))
    m_intents = m_features = m_transfers = m_primaries = 0;
  return status;
}

WaylandColorCapabilityPublication CWaylandColorCapabilityCallbackState::GetPublication() const
{
  std::unique_lock lock(m_mutex);
  return m_capabilityState.GetPublication();
}

bool CWaylandColorCapabilityCallbackState::IsIntentSupported(uint32_t intent) const
{
  std::unique_lock lock(m_mutex);
  return IsBitSupported(m_intents, intent);
}

bool CWaylandColorCapabilityCallbackState::IsFeatureSupported(uint32_t feature) const
{
  std::unique_lock lock(m_mutex);
  return IsBitSupported(m_features, feature);
}

bool CWaylandColorCapabilityCallbackState::IsTransferSupported(uint32_t transfer) const
{
  std::unique_lock lock(m_mutex);
  return IsBitSupported(m_transfers, transfer);
}

bool CWaylandColorCapabilityCallbackState::IsPrimariesSupported(uint32_t primaries) const
{
  std::unique_lock lock(m_mutex);
  return IsBitSupported(m_primaries, primaries);
}

} // namespace KODI::WINDOWING::WAYLAND

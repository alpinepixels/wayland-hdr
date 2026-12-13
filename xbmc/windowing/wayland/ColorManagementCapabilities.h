/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>
#include <memory>
#include <mutex>

namespace KODI::WINDOWING::WAYLAND
{

class TestWaylandColorManagementCapabilities_GenerationExhaustionIsFailureAtomic_Test;
class TestWaylandColorManagementCapabilities_BindingGenerationExhaustionIsFailureAtomic_Test;
class TestWaylandColorManagementCapabilities_SemanticExhaustionDuringRemovalIsExposed_Test;
class TestWaylandColorManagementCapabilities_SemanticExhaustionDuringRebindingIsExposed_Test;
class TestWaylandColorManagementCapabilities_SemanticExhaustionDuringEventIsExposed_Test;

enum class WaylandColorCapabilityStatus
{
  UNAVAILABLE,
  INCOMPLETE,
  AVAILABLE,
};

enum class WaylandColorCapabilityFeature
{
  PARAMETRIC_IMAGE_DESCRIPTION,
  MASTERING_DISPLAY_METADATA,
  SET_LUMINANCES,
  EXTENDED_TARGET_VOLUME,
  OTHER,
};

enum class WaylandColorCapabilityTransfer
{
  SDR,
  PQ,
  HLG,
  OTHER,
  LINEAR,
};

enum class WaylandColorCapabilityPrimaries
{
  BT709,
  BT2020,
  OTHER,
};

struct WaylandColorCapabilitySnapshot
{
  WaylandColorCapabilityStatus status{WaylandColorCapabilityStatus::UNAVAILABLE};
  bool supportsSdrTransfer{false};
  bool supportsPqTransfer{false};
  bool advertisesHlgTransfer{false};
  bool supportsBt709Primaries{false};
  bool supportsBt2020Primaries{false};
  bool supportsParametricImageDescription{false};
  bool supportsMasteringDisplayPrimaries{false};
  bool supportsMasteringLuminance{false};
  bool supportsMaxCll{false};
  bool supportsMaxFall{false};
  // A candidate PQ image description requires this exact rendering intent. Keep it in the
  // generation-bearing publication rather than consulting the callback mask separately.
  bool supportsPerceptualRenderingIntent{false};
  uint64_t generation{0};
  bool supportsLinearTransfer{false};
  bool supportsSetLuminances{false};

  [[nodiscard]] bool IsStructurallyValid() const;

  // Protocol advertisement is not proof of an end-to-end native HLG path.
  [[nodiscard]] constexpr bool SupportsNativeHlg() const { return false; }

  // The colour-management protocol does not establish buffer/output range authority.
  [[nodiscard]] constexpr bool HasOutputRange() const { return false; }
};

enum class WaylandColorCapabilityUpdateStatus
{
  UPDATED,
  UNCHANGED,
  STALE_BINDING,
  UNRELATED_GLOBAL,
  OWNER_EXPIRED,
  INVALID_STATE,
  GENERATION_EXHAUSTED,
};

enum class WaylandColorCapabilityPublicationStatus
{
  TRUSTED,
  TERMINAL_FAULT,
};

struct WaylandColorCapabilityBindingResult
{
  WaylandColorCapabilityUpdateStatus status{WaylandColorCapabilityUpdateStatus::INVALID_STATE};
  uint64_t bindingGeneration{0};
};

// The snapshot is the last immutable semantic value. When publicationStatus is
// TERMINAL_FAULT it is retained for diagnostics only and must not be treated as
// current capability authority. lastUpdateStatus describes the most recent
// attempted publication, including rejected stale callbacks.
struct WaylandColorCapabilityPublication
{
  WaylandColorCapabilitySnapshot snapshot;
  WaylandColorCapabilityPublicationStatus publicationStatus{
      WaylandColorCapabilityPublicationStatus::TRUSTED};
  WaylandColorCapabilityUpdateStatus lastUpdateStatus{
      WaylandColorCapabilityUpdateStatus::UNCHANGED};
  WaylandColorCapabilityUpdateStatus terminalFaultStatus{
      WaylandColorCapabilityUpdateStatus::UNCHANGED};
  uint32_t activeGlobalName{0};
  uint64_t activeBindingGeneration{0};

  [[nodiscard]] bool IsTrustworthy() const
  {
    return publicationStatus == WaylandColorCapabilityPublicationStatus::TRUSTED &&
           snapshot.IsStructurallyValid();
  }

  //! Parametric linear BT.709 with explicit reference luminance. Capability only;
  //! an exact prepared description and attachment are still required for presentation.
  [[nodiscard]] bool SupportsLinearSdrImageDescription() const noexcept
  {
    return IsTrustworthy() && snapshot.status == WaylandColorCapabilityStatus::AVAILABLE &&
           snapshot.supportsParametricImageDescription && snapshot.supportsLinearTransfer &&
           snapshot.supportsBt709Primaries && snapshot.supportsSetLuminances &&
           snapshot.supportsPerceptualRenderingIntent && activeGlobalName != 0 &&
           activeBindingGeneration != 0;
  }

  [[nodiscard]] bool SupportsLinearHdrImageDescription() const noexcept
  {
    return IsTrustworthy() && snapshot.status == WaylandColorCapabilityStatus::AVAILABLE &&
           snapshot.supportsParametricImageDescription && snapshot.supportsLinearTransfer &&
           snapshot.supportsBt2020Primaries && snapshot.supportsSetLuminances &&
           snapshot.supportsPerceptualRenderingIntent && activeGlobalName != 0 &&
           activeBindingGeneration != 0;
  }

  [[nodiscard]] bool SupportsPqImageDescription() const noexcept
  {
    return IsTrustworthy() && snapshot.status == WaylandColorCapabilityStatus::AVAILABLE &&
           snapshot.supportsParametricImageDescription && snapshot.supportsPqTransfer &&
           snapshot.supportsBt2020Primaries && snapshot.supportsPerceptualRenderingIntent &&
           activeGlobalName != 0 && activeBindingGeneration != 0;
  }
};

struct WaylandCandidateImageDescriptionAuthoritySnapshot
{
  WaylandColorCapabilityPublication publication;
  uint64_t colorManagerOwnerIdentity{0};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return colorManagerOwnerIdentity != 0 && publication.IsTrustworthy();
  }
};

// One coherent read boundary for the callback publication and the long-lived Wayland color-manager
// owner identity used by candidate-scoped description preparation.
class CWaylandColorCapabilityState
{
public:
  CWaylandColorCapabilityState();

  [[nodiscard]] WaylandColorCapabilityBindingResult BeginDiscovery(uint32_t globalName);
  [[nodiscard]] WaylandColorCapabilityUpdateStatus AdvertiseFeature(
      uint64_t bindingGeneration, WaylandColorCapabilityFeature feature);
  [[nodiscard]] WaylandColorCapabilityUpdateStatus AdvertiseTransfer(
      uint64_t bindingGeneration, WaylandColorCapabilityTransfer transfer);
  [[nodiscard]] WaylandColorCapabilityUpdateStatus AdvertisePrimaries(
      uint64_t bindingGeneration, WaylandColorCapabilityPrimaries primaries);
  [[nodiscard]] WaylandColorCapabilityUpdateStatus AdvertisePerceptualRenderingIntent(
      uint64_t bindingGeneration);
  [[nodiscard]] WaylandColorCapabilityUpdateStatus CompleteDiscovery(uint64_t bindingGeneration);
  [[nodiscard]] WaylandColorCapabilityUpdateStatus ResetUnavailable(uint32_t globalName,
                                                                    uint64_t bindingGeneration);
  [[nodiscard]] WaylandColorCapabilityUpdateStatus ValidateBinding(uint64_t bindingGeneration);

  [[nodiscard]] WaylandColorCapabilitySnapshot GetSnapshot() const;
  [[nodiscard]] WaylandColorCapabilityPublication GetPublication() const;

private:
  friend class TestWaylandColorManagementCapabilities_GenerationExhaustionIsFailureAtomic_Test;
  friend class
      TestWaylandColorManagementCapabilities_BindingGenerationExhaustionIsFailureAtomic_Test;
  friend class TestWaylandColorManagementCapabilities_SemanticExhaustionDuringRemovalIsExposed_Test;
  friend class
      TestWaylandColorManagementCapabilities_SemanticExhaustionDuringRebindingIsExposed_Test;
  friend class TestWaylandColorManagementCapabilities_SemanticExhaustionDuringEventIsExposed_Test;

  [[nodiscard]] WaylandColorCapabilityUpdateStatus PublishLocked(
      const WaylandColorCapabilitySnapshot& candidate);
  [[nodiscard]] WaylandColorCapabilityUpdateStatus ValidateBindingLocked(
      uint64_t bindingGeneration);
  void RecordResultLocked(WaylandColorCapabilityUpdateStatus status);

  mutable std::mutex m_mutex;
  WaylandColorCapabilitySnapshot m_snapshot;
  WaylandColorCapabilityPublicationStatus m_publicationStatus{
      WaylandColorCapabilityPublicationStatus::TRUSTED};
  WaylandColorCapabilityUpdateStatus m_lastUpdateStatus{
      WaylandColorCapabilityUpdateStatus::UNCHANGED};
  WaylandColorCapabilityUpdateStatus m_terminalFaultStatus{
      WaylandColorCapabilityUpdateStatus::UNCHANGED};
  uint64_t m_lastBindingGeneration{0};
  uint32_t m_activeGlobalName{0};
  uint64_t m_activeBindingGeneration{0};

  void SetGenerationForTest(uint64_t generation);
  void SetBindingGenerationForTest(uint64_t generation);
};

// This is the sole state captured indirectly by colour-manager protocol event
// handlers. It serializes binding qualification, semantic publication and the
// legacy capability masks still consumed by CColorManager.
class CWaylandColorCapabilityCallbackState
{
public:
  [[nodiscard]] WaylandColorCapabilityBindingResult BeginDiscovery(uint32_t globalName);
  [[nodiscard]] WaylandColorCapabilityUpdateStatus HandleIntent(uint64_t bindingGeneration,
                                                                uint32_t intent,
                                                                uint32_t perceptualIntentValue =
                                                                    UINT32_MAX);
  [[nodiscard]] WaylandColorCapabilityUpdateStatus HandleFeature(
      uint64_t bindingGeneration, WaylandColorCapabilityFeature feature, uint32_t protocolFeature);
  [[nodiscard]] WaylandColorCapabilityUpdateStatus HandleTransfer(
      uint64_t bindingGeneration,
      WaylandColorCapabilityTransfer transfer,
      uint32_t protocolTransfer);
  [[nodiscard]] WaylandColorCapabilityUpdateStatus HandlePrimaries(
      uint64_t bindingGeneration,
      WaylandColorCapabilityPrimaries primaries,
      uint32_t protocolPrimaries);
  [[nodiscard]] WaylandColorCapabilityUpdateStatus HandleDone(uint64_t bindingGeneration);
  [[nodiscard]] WaylandColorCapabilityUpdateStatus RemoveBinding(uint32_t globalName,
                                                                 uint64_t bindingGeneration);

  [[nodiscard]] WaylandColorCapabilityPublication GetPublication() const;
  [[nodiscard]] bool IsIntentSupported(uint32_t intent) const;
  [[nodiscard]] bool IsFeatureSupported(uint32_t feature) const;
  [[nodiscard]] bool IsTransferSupported(uint32_t transfer) const;
  [[nodiscard]] bool IsPrimariesSupported(uint32_t primaries) const;

private:
  [[nodiscard]] static bool IsAccepted(WaylandColorCapabilityUpdateStatus status);
  [[nodiscard]] static bool IsBitSupported(uint32_t bits, uint32_t value);
  static void SetBit(uint32_t& bits, uint32_t value);

  mutable std::mutex m_mutex;
  CWaylandColorCapabilityState m_capabilityState;
  uint32_t m_intents{0};
  uint32_t m_features{0};
  uint32_t m_transfers{0};
  uint32_t m_primaries{0};
};

} // namespace KODI::WINDOWING::WAYLAND

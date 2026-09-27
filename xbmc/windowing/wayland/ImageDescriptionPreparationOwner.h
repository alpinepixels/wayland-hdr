/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "ImageDescriptionPreparation.h"
#include "cores/VideoPlayer/VideoAuthorityRevocation.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>

namespace KODI::WINDOWING::WAYLAND
{

struct WaylandImageDescriptionPreparationOwnerSnapshot
{
  uint64_t ownerIdentity{0};
  uint64_t bindingGeneration{0};
  uint64_t surfaceLifetimeToken{0};
  uint64_t lastSurfaceLifetimeToken{0};
  uint64_t revocationGeneration{0};
  uint64_t preparedResourceGeneration{0};
  bool shutdownPending{false};
  bool shutdownComplete{false};
};

// Production logical owner for one not-yet-active Wayland image-description resource.
// It participates in the Phase 5 deferred target registry, but owns no surface activation
// authority. Physical destruction remains generation-qualified and owner-thread confined.
class CWaylandImageDescriptionPreparationOwner final
  : public KODI::VIDEO::IVideoAuthorityDeferredTarget
{
public:
  explicit CWaylandImageDescriptionPreparationOwner(uint64_t ownerIdentity = 0);

  [[nodiscard]] KODI::VIDEO::VideoAuthorityRevocationTarget GetTarget() const noexcept override;
  [[nodiscard]] KODI::VIDEO::VideoAuthorityDeferredBindingKind GetBindingKind()
      const noexcept override;
  [[nodiscard]] KODI::VIDEO::VideoAuthorityTargetResult Revoke(
      const KODI::VIDEO::VideoAuthorityDeferredTargetRequest& request) override;

  [[nodiscard]] bool SetBindingGeneration(uint64_t bindingGeneration);
  [[nodiscard]] bool ClearBindingGeneration(uint64_t bindingGeneration);

  [[nodiscard]] bool ResumeAfterOwnerAdmissionOpen();
  [[nodiscard]] uint64_t BeginSurfaceLifetime();
  [[nodiscard]] bool EndSurfaceLifetime();

  [[nodiscard]] bool ValidateRequest(
      const WaylandImageDescriptionPreparationRequest& request) const;
  [[nodiscard]] bool AdoptPreparation(
      std::shared_ptr<CWaylandImageDescriptionPreparation> preparation);
  [[nodiscard]] WaylandImageDescriptionAttachmentResult RequestAttachment(
      uint64_t preparedResourceGeneration);
  // expected is the retained protocol object's immutable creation snapshot. This owner checks
  // mutable READY state from m_currentPreparation before transferring the exact lifetime.
  [[nodiscard]] WaylandImageDescriptionPromotionTransferResult TransferReadyForPromotion(
      const WaylandImageDescriptionPreparationSnapshot& expected);
  // Retires only the still-owner-held rejected candidate. A promoted LKG is intentionally not
  // reachable through this preparation-owner path.
  [[nodiscard]] WaylandImageDescriptionRetirementResult RetireExactPreparation(
      uint64_t preparedResourceGeneration);
  [[nodiscard]] bool ReleaseCompletedPreparation();

  [[nodiscard]] bool PrepareForOwnerAdmissionClose(std::chrono::milliseconds timeout);
  [[nodiscard]] bool PrepareForOwnerAdmissionClose();

  [[nodiscard]] WaylandImageDescriptionPreparationOwnerSnapshot GetSnapshot() const;
  [[nodiscard]] bool HasCandidateScopedPreparation() const;

private:
  [[nodiscard]] KODI::VIDEO::VideoAuthorityTargetResult RevokeCurrentPreparation();
  [[nodiscard]] KODI::VIDEO::VideoAuthorityTargetResult NoObligation() const;
  [[nodiscard]] KODI::VIDEO::VideoAuthorityTargetResult CleanupResult(
      KODI::VIDEO::VideoAuthorityTargetOutcome outcome,
      KODI::VIDEO::VideoAuthorityCleanupState state,
      uint64_t preparedResourceGeneration) const;
  [[nodiscard]] KODI::VIDEO::VideoAuthorityTargetResult FailedCleanupResult(
      uint64_t preparedResourceGeneration) const;
  [[nodiscard]] bool AdvanceRevocationGenerationLocked();
  [[nodiscard]] bool PrepareForOwnerAdmissionCloseImpl(
      std::optional<std::chrono::milliseconds> timeout);

  const uint64_t m_ownerIdentity;
  mutable std::mutex m_mutex;
  uint64_t m_bindingGeneration{0};
  uint64_t m_surfaceLifetimeToken{0};
  uint64_t m_lastSurfaceLifetimeToken{0};
  uint64_t m_revocationGeneration{1};
  bool m_shutdownPending{false};
  bool m_shutdownComplete{false};
  std::shared_ptr<CWaylandImageDescriptionPreparation> m_currentPreparation;
};

} // namespace KODI::WINDOWING::WAYLAND

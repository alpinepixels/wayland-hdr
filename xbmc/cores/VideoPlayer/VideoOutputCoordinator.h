/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDCodecs/Video/VideoFrameIdentity.h"
#include "PresentationTargetCoordinator.h"
#include "VideoColorPolicy.h"
#include "VideoOutputSemanticTypes.h"
#include "VideoRenderers/RenderFrameHandle.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace KODI::VIDEO
{

enum class OutputAuthorizationOwner
{
  PRESENTATION,
  SYSTEM_NEUTRAL,
};

struct OutputPresentationAuthorization
{
  OutputAuthorizationOwner owner{OutputAuthorizationOwner::PRESENTATION};
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  uint64_t rendererGeneration{0};
  uint64_t displayGeneration{0};
  uint64_t settingsGeneration{0};
  std::optional<PresentationTargetUseCorrelation> targetUse;

  [[nodiscard]] bool IsValid() const;
};

struct PhysicalOutputSurfaceContract
{
  OutputSurfaceEncoding encoding{OutputSurfaceEncoding::SDR};
  uint8_t channelDepth{8};
  OutputColorRange range{OutputColorRange::FULL};
};

struct OutputImageDescriptionContract
{
  OutputSurfaceEncoding encoding{OutputSurfaceEncoding::SDR};
  OutputColorPrimaries primaries{OutputColorPrimaries::BT709};
  OutputColorTransfer transfer{OutputColorTransfer::SDR};
  OutputColorRange range{OutputColorRange::FULL};
  VideoStaticHdrMetadata staticMetadata;
};

enum class VideoRenderTargetFormat
{
  RGBA8,
  RGBA16_FLOAT,
  // The standalone libplacebo provider requests a floating RGBA format with
  // at least 16 bits per component. Preserve that backend-neutral precision
  // class instead of narrowing a dynamically selected format to RGBA16F.
  RGBA16_FLOAT_OR_BETTER,
};

struct VideoRenderTargetContract
{
  OutputEncoding encoding{OutputEncoding::INVALID};
  OutputColorPrimaries primaries{OutputColorPrimaries::BT709};
  OutputColorTransfer transfer{OutputColorTransfer::SDR};
  OutputColorRange range{OutputColorRange::FULL};
  std::optional<float> minimumLuminanceNits;
  std::optional<float> peakLuminanceNits;
  HdrOutputLuminanceSource luminanceSource{HdrOutputLuminanceSource::NONE};
  uint32_t width{0};
  uint32_t height{0};
  VideoRenderTargetFormat format{VideoRenderTargetFormat::RGBA16_FLOAT};
  uint64_t executionContextGeneration{0};
};

enum class GuiCompositeEncoding
{
  SDR_DIRECT,
  SDR_IN_PQ,
  SDR_IN_HLG,
};

struct GuiCompositeContract
{
  GuiCompositeEncoding encoding{GuiCompositeEncoding::SDR_DIRECT};
  float sdrReferenceWhiteNits{0.0F};
  OutputColorRange range{OutputColorRange::FULL};
};

struct VideoOutputContracts
{
  PhysicalOutputSurfaceContract surface;
  OutputImageDescriptionContract metadata;
  VideoRenderTargetContract target;
  GuiCompositeContract gui;
};

enum class OutputContractAction
{
  NONE,
  UPDATE_IMAGE_DESCRIPTION,
  UPDATE_GUI_COMPOSITE,
  REBUILD_RENDER_TARGET,
  TRANSITION_SURFACE,
};

struct VideoOutputContractChangePlan
{
  OutputContractAction surface{OutputContractAction::NONE};
  OutputContractAction metadata{OutputContractAction::NONE};
  OutputContractAction target{OutputContractAction::NONE};
  OutputContractAction gui{OutputContractAction::NONE};
};

[[nodiscard]] bool HasSamePhysicalOutputSurfaceContract(const PhysicalOutputSurfaceContract& left,
                                                        const PhysicalOutputSurfaceContract& right);
[[nodiscard]] bool HasSameOutputImageDescriptionContract(
    const OutputImageDescriptionContract& left, const OutputImageDescriptionContract& right);
[[nodiscard]] bool HasSameVideoRenderTargetContract(const VideoRenderTargetContract& left,
                                                    const VideoRenderTargetContract& right);
[[nodiscard]] bool HasSameGuiCompositeContract(const GuiCompositeContract& left,
                                               const GuiCompositeContract& right);
[[nodiscard]] bool HasSameVideoOutputContracts(const VideoOutputContracts& left,
                                               const VideoOutputContracts& right);
[[nodiscard]] VideoOutputContractChangePlan ClassifyVideoOutputContractChange(
    const VideoOutputContracts& active, const VideoOutputContracts& requested);
[[nodiscard]] std::optional<uint64_t> NextOutputCoordinatorGeneration(uint64_t current);

struct OutputResourceToken
{
  uint64_t generation{0};

  [[nodiscard]] bool IsValid() const { return generation != 0; }
};

struct OutputResourceTokens
{
  std::optional<OutputResourceToken> surface;
  std::optional<OutputResourceToken> metadata;
  std::optional<OutputResourceToken> target;
  std::optional<OutputResourceToken> gui;
};

struct ActiveOutputRecord
{
  enum class PhysicalAvailability
  {
    DRAWABLE,
    PREVIOUS_SURFACE_DESTROYED,
  };

  uint64_t outputGeneration{0};
  uint64_t transitionGeneration{0};
  OutputPresentationAuthorization authorization;
  VideoOutputContracts contracts;
  OutputResourceTokens resources;
  PhysicalAvailability physicalAvailability{PhysicalAvailability::DRAWABLE};

  [[nodiscard]] bool IsDrawable() const
  {
    return physicalAvailability == PhysicalAvailability::DRAWABLE;
  }
};

enum class PendingOutputState
{
  REQUESTED,
  READY,
  ACTIVATING,
  PREVIOUS_SURFACE_DESTROYED,
  ACTIVATION_FAILED_PRESERVED,
};

enum class PreviousSurfaceDisposition
{
  NOT_PRESENT,
  PRESERVED,
  DESTROYED,
};

struct DestructiveActivationAttempt
{
  uint64_t generation{0};
  std::optional<PreviousSurfaceDisposition> previousSurface;
  std::optional<OutputResourceToken> terminalPreviousSurfaceToken;
};

enum class OutputTransitionFailure
{
  NONE,
  UNSUPPORTED,
  STALE_PRESENTATION,
  STALE_GENERATION,
  PREREQUISITE_FAILED,
  DESTRUCTIVE_ACTIVATION_FAILED,
  RESTORATION_FAILED,
  TIMEOUT,
  CANCELLED,
  DISPLAY_LOST,
};

struct PendingOutputRecord
{
  uint64_t transitionGeneration{0};
  PendingOutputState state{PendingOutputState::REQUESTED};
  OutputPresentationAuthorization authorization;
  VideoOutputContracts contracts;
  OutputResourceTokens preparedResources;
  std::optional<DestructiveActivationAttempt> destructiveActivation;
  uint64_t deadline{0};
};

enum class OutputResourceKind
{
  SURFACE,
  METADATA,
  RENDER_TARGET,
  GUI_COMPOSITE,
};

enum class OutputResourceCompletion
{
  TERMINAL_SUCCESS,
  TERMINAL_FAILURE,
};

enum class OutputResourceRetirementState
{
  NOT_REQUIRED,
  PENDING,
  COMPLETE,
  FAILED,
};

struct RetiringOutputResource
{
  std::optional<OutputResourceToken> token;
  OutputResourceRetirementState state{OutputResourceRetirementState::NOT_REQUIRED};
};

enum class RetiringOutputState
{
  PENDING,
  FAILED,
};

struct RetiringOutputRecord
{
  uint64_t retirementGeneration{0};
  std::optional<uint64_t> outputGeneration;
  std::optional<PresentationTargetUseCorrelation> targetUse;
  RetiringOutputState state{RetiringOutputState::PENDING};
  RetiringOutputResource surface;
  RetiringOutputResource metadata;
  RetiringOutputResource target;
  RetiringOutputResource gui;

  [[nodiscard]] bool IsTerminallyComplete() const;
};

enum class OutputCoordinatorResultCode
{
  REQUESTED,
  REBOUND_ACTIVE,
  READY,
  DESTRUCTIVE_ACTIVATION_STARTED,
  PREVIOUS_SURFACE_PRESERVED,
  PREVIOUS_SURFACE_DESTROYED,
  ACTIVATED,
  RESTORED_ACTIVE,
  ACTIVATION_FAILED_INACTIVE,
  CANCELLED_OLDER_PENDING,
  FAILED_PRESERVED_ACTIVE,
  RESTORATION_FAILED_INACTIVE,
  RETIREMENT_UPDATED,
  RETIREMENT_COMPLETE,
  INVALID_AUTHORIZATION,
  INVALID_CONTRACT,
  INVALID_PREREQUISITES,
  NO_PENDING_TRANSITION,
  STALE_TRANSITION,
  STALE_RESOURCE_COMPLETION,
  DUPLICATE_RESOURCE_OWNERSHIP,
  GENERATION_EXHAUSTED,
  TRANSITION_IN_PROGRESS,
};

struct OutputCoordinatorGenerationState
{
  uint64_t transitionGeneration{0};
  uint64_t outputGeneration{0};
  uint64_t activationAttemptGeneration{0};
};

struct OutputCoordinatorResult
{
  constexpr OutputCoordinatorResult(
      OutputCoordinatorResultCode resultCode = OutputCoordinatorResultCode::INVALID_CONTRACT,
      uint64_t resultTransitionGeneration = 0,
      std::optional<uint64_t> resultOutputGeneration = std::nullopt,
      std::optional<uint64_t> resultCancelledTransitionGeneration = std::nullopt,
      OutputTransitionFailure resultFailure = OutputTransitionFailure::NONE,
      std::optional<uint64_t> resultActivationAttemptGeneration = std::nullopt)
    : code(resultCode),
      transitionGeneration(resultTransitionGeneration),
      outputGeneration(resultOutputGeneration),
      cancelledTransitionGeneration(resultCancelledTransitionGeneration),
      failure(resultFailure),
      activationAttemptGeneration(resultActivationAttemptGeneration)
  {
  }

  OutputCoordinatorResultCode code{OutputCoordinatorResultCode::INVALID_CONTRACT};
  uint64_t transitionGeneration{0};
  std::optional<uint64_t> outputGeneration;
  std::optional<uint64_t> cancelledTransitionGeneration;
  OutputTransitionFailure failure{OutputTransitionFailure::NONE};
  std::optional<uint64_t> activationAttemptGeneration;
};

class VideoOutputCoordinator
{
public:
  explicit VideoOutputCoordinator(OutputCoordinatorGenerationState generations = {})
    : m_transitionGeneration(generations.transitionGeneration),
      m_outputGeneration(generations.outputGeneration),
      m_activationAttemptGeneration(generations.activationAttemptGeneration)
  {
  }

  [[nodiscard]] const std::optional<ActiveOutputRecord>& GetActive() const { return m_active; }
  // Raw coordinator inspection. Live video, GUI, and output consumers must use
  // GetDrawableActive() so destroyed physical surfaces cannot be selected.
  [[nodiscard]] const ActiveOutputRecord* GetDrawableActive() const
  {
    return m_active && m_active->IsDrawable() && m_active->resources.surface &&
                   m_active->resources.surface->IsValid()
               ? &*m_active
               : nullptr;
  }
  [[nodiscard]] const std::optional<PendingOutputRecord>& GetPending() const { return m_pending; }
  [[nodiscard]] const std::vector<RetiringOutputRecord>& GetRetiring() const { return m_retiring; }
  [[nodiscard]] PresentationTargetRetirementEvidenceState
  ObservePresentationTargetOutputRetirement(
      const PresentationTargetUseCorrelation& target) const;

  [[nodiscard]] OutputCoordinatorResult Request(
      const OutputPresentationAuthorization& authorization,
      const VideoOutputContracts& contracts,
      uint64_t deadline);
  [[nodiscard]] OutputCoordinatorResult MarkReady(uint64_t transitionGeneration,
                                                  const OutputResourceTokens& prerequisites);
  [[nodiscard]] OutputCoordinatorResult BeginDestructiveActivation(uint64_t transitionGeneration);
  [[nodiscard]] OutputCoordinatorResult RecordPreviousSurfaceDisposition(
      uint64_t transitionGeneration,
      uint64_t activationAttemptGeneration,
      PreviousSurfaceDisposition disposition);
  [[nodiscard]] OutputCoordinatorResult Activate(
      uint64_t transitionGeneration,
      std::optional<OutputResourceToken> surfaceToken,
      std::optional<uint64_t> activationAttemptGeneration = std::nullopt);
  [[nodiscard]] OutputCoordinatorResult FailPending(uint64_t transitionGeneration,
                                                    OutputTransitionFailure failure);
  [[nodiscard]] OutputCoordinatorResult FailDestructiveActivation(
      uint64_t transitionGeneration,
      uint64_t activationAttemptGeneration,
      OutputTransitionFailure failure);
  [[nodiscard]] OutputCoordinatorResult RestoreActive(uint64_t transitionGeneration,
                                                      uint64_t activationAttemptGeneration,
                                                      OutputResourceToken restoredSurfaceToken);
  [[nodiscard]] OutputCoordinatorResult FailRestoration(uint64_t transitionGeneration,
                                                        uint64_t activationAttemptGeneration);
  [[nodiscard]] OutputCoordinatorResult CompleteRetiringResource(
      uint64_t retirementGeneration,
      OutputResourceKind kind,
      uint64_t resourceGeneration,
      OutputResourceCompletion completion);
  [[nodiscard]] bool HasDuplicateResourceOwnership() const;

private:
  [[nodiscard]] std::optional<uint64_t> AllocateTransitionGeneration();
  [[nodiscard]] std::optional<uint64_t> AllocateOutputGeneration();
  [[nodiscard]] std::optional<uint64_t> AllocateActivationAttemptGeneration();
  void RetireResources(uint64_t retirementGeneration,
                       const OutputResourceTokens& resources,
                       std::optional<uint64_t> outputGeneration,
                       std::optional<PresentationTargetUseCorrelation> targetUse = std::nullopt);
  void CancelPendingForReplacement();

  std::optional<ActiveOutputRecord> m_active;
  std::optional<PendingOutputRecord> m_pending;
  std::vector<RetiringOutputRecord> m_retiring;
  uint64_t m_transitionGeneration{0};
  uint64_t m_outputGeneration{0};
  uint64_t m_activationAttemptGeneration{0};
};

} // namespace KODI::VIDEO

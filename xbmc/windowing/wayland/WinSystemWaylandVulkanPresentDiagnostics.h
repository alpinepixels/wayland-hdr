/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Internal to WinSystemWaylandVulkan*.cpp: value carriers for PresentRender's recorder-only
// diagnostics. They hold copies or borrowed pointers of facts the owner pass already decided;
// none carries ownership or authority, and none outlives the call that receives it.

#include "WinSystemWaylandVulkan.h"
#include "cores/VideoPlayer/PresentationTargetCoordinator.h"
#include "cores/VideoPlayer/VideoOutputCoordinator.h"
#include "cores/VideoPlayer/VideoOutputSemanticTypes.h"
#include "rendering/vulkan/VulkanRuntimeBundle.h"
#include "rendering/vulkan/VulkanRuntimeFrameCoordinator.h"
#include "utils/FlightRecorder.h"
#include "utils/RenderEligibilityDiagnostics.h"

#include <cstdint>
#include <optional>

namespace KODI::WINDOWING::WAYLAND
{
struct CWinSystemWaylandVulkan::PresentRenderLateTDiagnosticFacts
{
  std::optional<KODI::VIDEO::VideoPresentationInfo> lateTCurrent;
  bool lateTTicketValidationEvaluated{};
  bool lateTTicketWasValid{};
  bool lateTPresentedSourceEvaluated{};
  std::optional<VideoPictureIdentity> lateTPresentedSource;
  bool lateTPresentedSourceWasPresent{};
  bool lateTPresentedSourceMatched{};
  bool currentTReadyForLateContinuation{};
  bool firstCandidatePresentation{};
  KODI::RENDERING::VULKAN::VulkanRuntimeBundle* runtime{};
  const KODI::VIDEO::PresentationTargetCoordinatorSnapshot* presentation{};
  const std::optional<KODI::VIDEO::PresentationTargetInstance>* presentationTarget{};
  KODI::RENDERING::VULKAN::VulkanRuntimeBundle* lateTRuntimeBeforePublish{};
  bool lateTContinuationInvoked{};
  bool producerReconciliationAttempted{};
  bool reconciledCurrentT{};
};

struct CWinSystemWaylandVulkan::PresentRenderEligibilityDiagnosticFacts
{
  KODI::RENDERING::VULKAN::VulkanRuntimeBundle* runtime{};
  bool videoAdmissionIdle{};
  const KODI::UTILS::RenderEligibilityProbe* probe{};
  uint64_t presentationFeedbackId{};
  uint64_t progressionCallsThisOpportunity{};
  uint64_t producerObservationStatus{};
  bool producerFactsObserved{};
  KODI::UTILS::FlightVideoWorkIdentity producerWorkIdentity{};
  uint64_t producerFactFlags{};
  uint64_t producerPendingTicketAuthority{};
  uint64_t producerPendingTicketValue{};
};

struct CWinSystemWaylandVulkan::PresentRenderCloseoutDiagnosticFacts
{
  KODI::RENDERING::VULKAN::VulkanRuntimeBundle* runtime{};
  const std::optional<KODI::VIDEO::PresentationTargetInstance>* presentationTarget{};
  bool rendered{};
  bool videoLayer{};
  KODI::RENDERING::VULKAN::VulkanRuntimeBundle::VulkanNativePresentationDisposition disposition{};
  uint64_t presentOpportunityIdentity{};
  uint64_t presentOpportunityStartNs{};
  const KODI::VIDEO::PresentationTargetIdentity* target{};
  uint64_t targetGeneration{};
  uint64_t presentationFeedbackId{};
};

struct CWinSystemWaylandVulkan::PresentRenderOwnerStopDiagnosticFacts
{
  KODI::RENDERING::VULKAN::VulkanRuntimeBundle* runtime{};
  const std::optional<KODI::VIDEO::PresentationTargetInstance>* presentationTarget{};
  uint64_t presentationFeedbackId{};
  bool presentationFeedbackCancelledForCallbackRetry{};
  const KODI::VIDEO::PresentationTargetCoordinatorSnapshot* postTargets{};
  KODI::RENDERING::VULKAN::VulkanRuntimeBundle::VulkanNativePresentationDisposition disposition{};
  PqFrameReadiness pqReadiness{PqFrameReadiness::NOT_PQ};
  bool retryAfterFrameCallback{};
  uint64_t presentOpportunityIdentity{};
  uint64_t progressionCallsThisOpportunity{};
};

struct CWinSystemWaylandVulkan::PublishVideoFrameInputFacts
{
  KODI::RENDERING::VULKAN::VulkanRuntimeBundle* runtime{};
  const KODI::VIDEO::VideoPresentationInfo* presentation{};
  KODI::UTILS::FlightVideoFrameResolutionReason videoFrameResolutionReason{};
  bool videoExpected{};
  const std::optional<KODI::RENDERING::VULKAN::VulkanRuntimeFrameInput::VideoFrame>* currentFrame{};
};

//! CanPrepareSuccessorWhileActive's arguments and the coordinator facts it observed once under
//! the transition-service lock.
struct CWinSystemWaylandVulkan::SuccessorGateFacts
{
  const KODI::RENDERING::VULKAN::VulkanRuntimeBundle* active{};
  const KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe* desired{};
  const KODI::RENDERING::VULKAN::VulkanNativeRuntimeSnapshot* snapshot{};
  const KODI::VIDEO::PresentationTargetCoordinatorSnapshot* presentation{};
  const std::optional<KODI::VIDEO::PendingOutputRecord>* coordinatorPending{};
  const std::optional<KODI::VIDEO::OutputTransitionCorrelation>* coordinatorPendingCorrelation{};
  bool coordinatorHasPreparedActivation{};
};
} // namespace KODI::WINDOWING::WAYLAND

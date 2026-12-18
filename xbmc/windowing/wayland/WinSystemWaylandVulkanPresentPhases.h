/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Internal to WinSystemWaylandVulkan.cpp: input carriers for PresentRender's readiness phases.
// Each holds values or borrowed pointers of PresentRender locals for the duration of one call.
// None carries ownership or authority.

#include "WinSystemWaylandVulkan.h"
#include "cores/VideoPlayer/PresentationTargetCoordinator.h"
#include "rendering/vulkan/VulkanRuntimeBundle.h"
#include "rendering/vulkan/VulkanRuntimeFrameCoordinator.h"
#include "utils/FlightRecorder.h"
#include "utils/RenderEligibilityDiagnostics.h"

#include <cstdint>
#include <optional>

namespace KODI::WINDOWING::WAYLAND
{
struct CWinSystemWaylandVulkan::PresentRenderFirstCandidateSdrInput
{
  KODI::RENDERING::VULKAN::VulkanRuntimeBundle* runtime{};
  const KODI::VIDEO::PresentationTargetCoordinatorSnapshot* presentation{};
  const std::optional<KODI::VIDEO::PresentationTargetInstance>* presentationTarget{};
  const std::optional<KODI::RENDERING::VULKAN::VulkanFirstCandidateSdrBinding>*
      firstCandidateSdrBinding{};
};

struct CWinSystemWaylandVulkan::PresentRenderSettledGuiInput
{
  bool frameCallbackReady{};
  bool rendered{};
  bool videoLayer{};
  bool firstCandidatePresentation{};
  bool pqSelected{};
  KODI::RENDERING::VULKAN::VulkanRuntimeBundle* runtime{};
  bool sdrPresentationAttemptedDuringProgression{};
  bool retryFirstCandidateAfterFrameCallback{};
  const KODI::VIDEO::PresentationTargetCoordinatorSnapshot* presentation{};
  const std::optional<KODI::VIDEO::PresentationTargetInstance>* presentationTarget{};
};

struct CWinSystemWaylandVulkan::PresentRenderVideoAdmissionInput
{
  bool steadyStateIdlePass{};
  KODI::RENDERING::VULKAN::VulkanRuntimeBundle* runtime{};
  bool rendered{};
  bool videoLayer{};
  bool latchWindowHeld{};
  uint64_t presentationFeedbackId{};
  uint64_t progressionCallsThisOpportunity{};
};

//! What the producer-wait certificate observed: its predicate probe and, while recording, the
//! producer facts the eligibility record reports.
struct CWinSystemWaylandVulkan::PresentRenderVideoAdmissionObservation
{
  KODI::UTILS::RenderEligibilityProbe probe;
  uint64_t producerObservationStatus{};
  KODI::UTILS::FlightVideoWorkIdentity producerWorkIdentity{};
  bool producerFactsObserved{};
  uint64_t producerFactFlags{};
  uint64_t producerPendingTicketAuthority{};
  uint64_t producerPendingTicketValue{};
};

struct CWinSystemWaylandVulkan::PresentRenderEarlySelectionInput
{
  bool steadyStateIdlePass{};
  bool rendered{};
  bool videoLayer{};
  bool frameCallbackReady{};
  bool latchWindowHeld{};
  bool sdrCompositionInFlight{};
  bool sdrPresentationAttemptedDuringProgression{};
  KODI::RENDERING::VULKAN::VulkanRuntimeBundle* runtime{};
  const KODI::VIDEO::PresentationTargetCoordinatorSnapshot* presentation{};
  PqFrameReadiness pqReadiness{PqFrameReadiness::NOT_PQ};
};
} // namespace KODI::WINDOWING::WAYLAND

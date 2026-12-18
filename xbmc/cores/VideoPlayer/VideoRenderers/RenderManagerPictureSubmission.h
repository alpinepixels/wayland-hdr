/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Internal to RenderManager.cpp: the request AddVideoPicture hands to its renderer phase. It
// borrows AddVideoPicture's locals for the duration of one call: inputs by value or const
// pointer, results as pointers to the same locals. It owns nothing.

#include "cores/VideoPlayer/VideoColorPolicy.h"
#include "cores/VideoPlayer/VideoFieldProcessingRequirement.h"
#include "cores/VideoPlayer/VideoOutputPreparationCollector.h"
#include "cores/VideoPlayer/VideoOutputPreparationRequest.h"
#include "cores/VideoPlayer/VideoScanPresentationPolicy.h"
#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "cores/VideoPlayer/VideoRenderers/RendererQualifiedExecution.h"

#include <cstdint>
#include <optional>

struct CRenderManager::PictureRendererSubmission
{
  // Inputs
  const VideoPicture* picture{};
  const PresentationReservation* reservation{};
  const std::optional<KODI::VIDEO::SourceScanMode>* executionScanMode{};
  bool directColorTransport{};
  uint64_t submissionLifecycleGeneration{};
  RenderFrameHandle handle;
  KODI::VIDEO::VideoScanDeinterlaceIntent fieldDeinterlaceIntent{};
  const std::optional<double>* exactFramePtsTicks{};
  const std::optional<KODI::VIDEO::VideoFieldProcessingRequirement>* progressiveFieldRequirement{};
  bool* vd5AdmissionLogged{};
  // Results, written in place
  bool* signalSubmissionCalled{};
  KODI::VIDEO::ColorOutputSignalSubmissionStatus* signalSubmission{};
  bool* submitVideoPictureCalled{};
  std::optional<KODI::VIDEO::RendererQualifiedExecutionAdmission>* qualifiedExecutionAdmission{};
  std::optional<KODI::VIDEO::CandidateFrameExecutionAuthorization>*
      candidateFrameExecutionAuthorization{};
  RendererSubmissionResult* submission{};
  bool* qualifiedExecutionRejected{};
  bool* graphOperationBusy{};
  bool* runtimePreparationPending{};
  bool* runtimeTransitionPending{};
  std::optional<KODI::VIDEO::VideoOutputPreparationRequest>* queuedPreparationRequest{};
  bool* preparationRequestAccepted{};
  bool* preparationRequiresImmediateOwner{};
  KODI::VIDEO::VideoFieldProcessingRequirement* fieldRequirement{};
  PresentationFrame* submittingFrame{};
  std::optional<KODI::VIDEO::QualifiedVideoExecution>* qualifiedExecution{};
  bool* wantsDoublePass{};
};

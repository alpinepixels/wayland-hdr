/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/VideoPlayer/QualifiedColorOperation.h"
#include "cores/VideoPlayer/VideoColorPolicy.h"
#include "cores/VideoPlayer/VideoColorRenderRequest.h"

namespace KODI::RENDERING::VULKAN
{

//! The executor facts that decide which catalogue operations the Vulkan runtime graph runs.
struct VulkanColorOperationFacts
{
  //! The graph's producer can contain the HDR10 signal for display adaptation.
  bool hdr10SignalContainment{false};
  KODI::VIDEO::DolbyVisionProcessingCapability dolbyVision{
      KODI::VIDEO::DolbyVisionProcessingCapability::NONE};
  KODI::VIDEO::Hdr10PlusCapability hdr10Plus{KODI::VIDEO::Hdr10PlusCapability::NONE};
};

/*!
 * \brief The catalogue operations the Vulkan executor admits: the single owner of what it runs.
 *
 * Every operation targets PQ. This executor has no SDR-output colour operation, so no HDR-to-SDR
 * tone map, and peak detection is never part of an admitted operation: HDR10 display adaptation
 * runs under the graph's own HDR10 signal containment instead.
 */
[[nodiscard]] KODI::VIDEO::QualifiedColorOperationSet VulkanAdmittedColorOperations(
    const VulkanColorOperationFacts& facts);

/*!
 * \brief Publish the declared set and the capabilities derived from it.
 *
 * Sets qualifiedOperations, toneMapMethods and peakDetection. Shared by the renderer and the
 * policy/executor guard test, so both see exactly what production advertises.
 */
void ApplyVulkanColorOperationCapabilities(KODI::VIDEO::RendererColorCapabilities& capabilities,
                                           const VulkanColorOperationFacts& facts,
                                           bool gpuExecutesPeakDetection);

enum class VulkanColorOperationAdmission
{
  ADMITTED,
  //! A qualified safe fallback the executor does not authorise (only HLG-to-PQ has one).
  FALLBACK_NOT_AUTHORIZED,
  //! Not a catalogue operation, or a catalogue operation this executor does not run.
  NOT_ADMITTED,
};

/*!
 * \brief Operation-shape admission: classify the request, then look it up in the declared set.
 *
 * Authority, generation and output-acknowledgement checks stay in AdmitQualifiedExecution().
 */
[[nodiscard]] VulkanColorOperationAdmission AdmitVulkanColorOperation(
    const KODI::VIDEO::VideoColorRenderRequest& request, const VulkanColorOperationFacts& facts);

} // namespace KODI::RENDERING::VULKAN

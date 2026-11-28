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

class VulkanRuntimeVideoGraph;

//! The executor facts that decide which catalogue operations the Vulkan runtime graph runs.
struct VulkanColorOperationFacts
{
  //! The graph's producer can contain the HDR10 signal for display adaptation.
  bool hdr10SignalContainment{false};
  KODI::VIDEO::DolbyVisionProcessingCapability dolbyVision{
      KODI::VIDEO::DolbyVisionProcessingCapability::NONE};
  KODI::VIDEO::Hdr10PlusCapability hdr10Plus{KODI::VIDEO::Hdr10PlusCapability::NONE};
  //! The graph's GPU runs libplacebo peak detection.
  bool peakDetection{false};
};

/*!
 * \brief The catalogue operations the Vulkan executor admits: the single owner of what it runs.
 *
 * The PQ operations, and HDR10 and HLG tone mapped to SDR. The SDR tone map's output is contained to
 * [0, SDR white] by the producer's OUTPUT-stage containment, which holds for every curve and with
 * peak detection, so peak detection is admitted there when the GPU runs it. HDR10 display
 * adaptation to PQ runs under the graph's own HDR10 signal containment, without peak detection.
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
                                           const VulkanColorOperationFacts& facts);

//! Copy realized backend facts without retaining a graph or granting execution authority.
[[nodiscard]] VulkanColorOperationFacts VulkanGraphColorOperationFacts(
    const VulkanRuntimeVideoGraph& graph);
[[nodiscard]] KODI::VIDEO::RendererColorCapabilities DescribeVulkanGraphColorCapabilities(
    const VulkanRuntimeVideoGraph& graph);

enum class VulkanColorOperationAdmission
{
  ADMITTED,
  //! A qualified safe fallback the executor does not authorise (HLG conversion supports one).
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

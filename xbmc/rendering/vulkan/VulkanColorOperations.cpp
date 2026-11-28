/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VulkanColorOperations.h"

#include "VulkanRuntimeVideoGraph.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboHdr10PlusCapability.h"

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboQualifiedColorOperation.h"

namespace KODI::RENDERING::VULKAN
{

KODI::VIDEO::QualifiedColorOperationSet VulkanAdmittedColorOperations(
    const VulkanColorOperationFacts& facts)
{
  using namespace KODI::VIDEO;
  using Kind = QualifiedColorOperationKind;
  QualifiedColorOperationSet operations;
  if (facts.hdr10SignalContainment)
    operations.Add(Kind::HDR10_TO_PQ);
  if (facts.hdr10Plus == Hdr10PlusCapability::PROCESS)
    operations.Add(Kind::HDR10_PLUS_TO_PQ);
  operations.Add(Kind::HLG_TO_PQ);
  operations.Add(Kind::HLG_TO_SDR);
  operations.Add(Kind::SDR_TO_PQ_REFERENCE_WHITE);
  if (facts.dolbyVision != DolbyVisionProcessingCapability::NONE)
    operations.Add(Kind::DOLBY_VISION_RESHAPE_TO_PQ);
  if (facts.dolbyVision == DolbyVisionProcessingCapability::RESIDUAL_FEL)
    operations.Add(Kind::DOLBY_VISION_FEL_TO_PQ);
  operations.Add(Kind::HDR10_TO_SDR);
  if (facts.peakDetection)
    operations.Add(Kind::HDR10_TO_SDR, true);
  return operations;
}

void ApplyVulkanColorOperationCapabilities(KODI::VIDEO::RendererColorCapabilities& capabilities,
                                           const VulkanColorOperationFacts& facts)
{
  using namespace KODI::VIDEO;
  const auto operations = VulkanAdmittedColorOperations(facts);
  capabilities.qualifiedOperations = operations;
  capabilities.toneMapMethods =
      AdmitsSdrToneMap(operations)
          ? VideoToneMapMethodCapability::REINHARD | VideoToneMapMethodCapability::HABLE |
                VideoToneMapMethodCapability::SPLINE | VideoToneMapMethodCapability::BT2390
          : VideoToneMapMethodCapability::NONE;
  // Only an operation the GPU runs with peak detection is in the set.
  capabilities.peakDetection = operations.AdmitsPeakDetection();
}

VulkanColorOperationFacts VulkanGraphColorOperationFacts(const VulkanRuntimeVideoGraph& graph)
{
  return {graph.SupportsHdr10SignalContainment(), graph.DolbyVisionCapability(),
          KODI::VIDEO::LIBPLACEBO::LibplaceboHdr10PlusCapability(),
          graph.SupportsPeakDetection()};
}

KODI::VIDEO::RendererColorCapabilities DescribeVulkanGraphColorCapabilities(
    const VulkanRuntimeVideoGraph& graph)
{
  KODI::VIDEO::RendererColorCapabilities capabilities;
  capabilities.sourceImport = VulkanRuntimeVideoGraph::ResolveSourceImportCapability(
      graph.SupportsSoftwareImport(), graph.SupportsHardwareImport(),
      graph.SupportsFieldAwareExecution());
  capabilities.renderTargetMode = graph.RenderTargetMode();
  // Both HLG conversion routes use imported linear-composition execution.
  // SDR conversion uses the shared libplacebo tone-map and output containment
  // contract; PQ conversion uses the qualified HDR output route.
  capabilities.hlg =
      (capabilities.sourceImport == KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE ||
       capabilities.sourceImport == KODI::VIDEO::SourceImportCapability::FIELD_AWARE_IMPORTABLE) &&
              capabilities.renderTargetMode ==
                  KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT
          ? KODI::VIDEO::HlgProcessingCapability::CONVERT_TO_PQ_OR_SDR
          : KODI::VIDEO::HlgProcessingCapability::NONE;
  capabilities.pqToneMapping =
      (capabilities.sourceImport == KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE ||
       capabilities.sourceImport == KODI::VIDEO::SourceImportCapability::FIELD_AWARE_IMPORTABLE) &&
      capabilities.renderTargetMode ==
          KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  // The declared operation set and everything derived from it (tone-map methods, peak detection):
  // advertising either without an admitting operation makes policy request work
  // AdmitQualifiedExecution() refuses.
  ApplyVulkanColorOperationCapabilities(capabilities, VulkanGraphColorOperationFacts(graph));
  capabilities.hdr10SignalContainment = graph.SupportsHdr10SignalContainment();
  capabilities.dolbyVision = graph.DolbyVisionCapability();
  capabilities.hdr10Plus = KODI::VIDEO::LIBPLACEBO::LibplaceboHdr10PlusCapability();
  // Every Vulkan video execution goes through the libplacebo params builder,
  // which maps and qualifies the scaler presets on DIRECT and processing routes.
  capabilities.scalerPresets = true;
  // The same builder executes brightness and contrast as libplacebo's colour adjustment where
  // policy grants them.
  capabilities.pictureAdjustments = true;
  // The builder also executes the debanding presets, grain-free.
  capabilities.debanding = true;
  return capabilities;
}

VulkanColorOperationAdmission AdmitVulkanColorOperation(
    const KODI::VIDEO::VideoColorRenderRequest& request, const VulkanColorOperationFacts& facts)
{
  using namespace KODI::VIDEO;
  const auto operation = LIBPLACEBO::ClassifyQualifiedColorOperation(request);
  const bool admitted = operation && VulkanAdmittedColorOperations(facts).Contains(*operation);
  // HLG conversion proves its qualified safe fallback (a Dolby Vision HLG-compatible base)
  // through the shared contract. Other fallback operations remain unauthorised.
  const bool qualifiedFallback =
      request.disposition == PolicyDisposition::SAFE_FALLBACK &&
      request.execution == ColorExecutionDisposition::SAFE_FALLBACK &&
      request.safeFallbackExecution == SafeFallbackExecution::QUALIFIED_PROCESSING;
  if (qualifiedFallback &&
      !(admitted &&
        (operation->kind == QualifiedColorOperationKind::HLG_TO_PQ ||
         operation->kind == QualifiedColorOperationKind::HLG_TO_SDR)))
    return VulkanColorOperationAdmission::FALLBACK_NOT_AUTHORIZED;
  return admitted ? VulkanColorOperationAdmission::ADMITTED
                  : VulkanColorOperationAdmission::NOT_ADMITTED;
}

} // namespace KODI::RENDERING::VULKAN

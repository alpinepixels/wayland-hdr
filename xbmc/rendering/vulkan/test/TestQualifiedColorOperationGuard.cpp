/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

// Policy/executor guard: whatever colour policy grants a declared executor, that executor admits.
// A capability advertised without an admitting operation fails here, not on hardware.
//
// Scope: grants made by ResolveVideoColorPolicy(). The SDR-to-PQ reference-white route is not a
// policy grant; RenderManager selects it from the owner-published output-processing intent, and
// both declared executors admit SDR_TO_PQ_REFERENCE_WHITE unconditionally.

#include "cores/VideoPlayer/VideoColorPolicy.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboQualifiedColorOperation.h"
#include "cores/VideoPlayer/test/VideoColorPolicyTestSources.h"
#include "rendering/vulkan/VulkanColorOperations.h"

#include <functional>
#include <optional>
#include <set>
#include <sstream>
#include <utility>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;
using namespace KODI::VIDEO::TEST;
using namespace KODI::RENDERING::VULKAN;

namespace
{
DisplayColorCapabilities Display(bool hdr)
{
  DisplayColorCapabilities display;
  display.generation = 12;
  display.capabilityQueryStatus = DisplayCapabilityQueryStatus::AVAILABLE;
  if (hdr)
  {
    display.hdrOutputRouteEnabled = true;
    display.pqBt2020 = true;
    display.peakLuminanceNits = 1000.0F;
    display.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  }
  return display;
}

RendererColorCapabilities CommonRenderer()
{
  RendererColorCapabilities renderer;
  renderer.generation = 11;
  renderer.sourceImport = SourceImportCapability::PROGRESSIVE_IMPORTABLE;
  renderer.pqToneMapping = true;
  renderer.scalerPresets = true;
  renderer.pictureAdjustments = true;
  renderer.debanding = true;
  return renderer;
}

// Mirrors VulkanVideoRenderer::GetColorCapabilities() for a graph with these facts.
RendererColorCapabilities VulkanRenderer(const VulkanColorOperationFacts& facts)
{
  auto renderer = CommonRenderer();
  renderer.renderTargetMode = VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  renderer.hlg = HlgProcessingCapability::CONVERT_TO_PQ;
  renderer.hdr10SignalContainment = facts.hdr10SignalContainment;
  renderer.dolbyVision = facts.dolbyVision;
  renderer.hdr10Plus = facts.hdr10Plus;
  // Exactly what VulkanVideoRenderer::GetColorCapabilities() derives.
  ApplyVulkanColorOperationCapabilities(renderer, facts);
  return renderer;
}

// Mirrors CRendererLibplacebo::GetColorCapabilities() on a GPU that runs peak detection.
RendererColorCapabilities StandaloneLibplaceboRenderer()
{
  auto renderer = CommonRenderer();
  renderer.sourceImport = SourceImportCapability::FIELD_AWARE_IMPORTABLE;
  renderer.dolbyVision = DolbyVisionProcessingCapability::RESHAPE_ONLY;
  renderer.hlg = HlgProcessingCapability::CONVERT_TO_PQ_OR_SDR;
  renderer.hdr10Plus = Hdr10PlusCapability::PROCESS;
  renderer.toneMapMethods = VideoToneMapMethodCapability::REINHARD |
                            VideoToneMapMethodCapability::HABLE |
                            VideoToneMapMethodCapability::SPLINE |
                            VideoToneMapMethodCapability::BT2390;
  renderer.peakDetection = true;
  renderer.qualifiedOperations = LIBPLACEBO::LibplaceboCatalogueOperations(true);
  return renderer;
}

// Build the request exactly as CRenderManager::AddVideoPicture does from a policy result.
VideoColorRenderRequest RequestFor(const VideoSourceColorState& source,
                                   const VideoColorPolicyResult& policy,
                                   const DisplayColorCapabilities& display)
{
  VideoColorRenderRequest request;
  request.identity = {1, 2, 3};
  request.handle = {0, 4};
  request.source = source;
  request.processing = policy.processing;
  request.desiredOutput = policy.desiredOutput;
  request.disposition = policy.disposition;
  request.execution = policy.execution;
  request.safeFallbackExecution = policy.safeFallbackExecution;
  request.reason = policy.reason;
  request.rendererGeneration = policy.rendererGeneration;
  request.rendererExecutionGeneration = 6;
  request.displayGeneration = policy.displayGeneration;
  request.settingsGeneration = policy.settingsGeneration;
  request.scanMode = SourceScanMode::PROGRESSIVE;
  request.displayPeakLuminanceNits = display.peakLuminanceNits;
  request.outputEnvironment = policy.outputEnvironment;
  request.outputProcessingIntent = policy.outputProcessingIntent;
  return request;
}

bool IsProcessingRequest(const VideoColorPolicyResult& policy)
{
  return policy.execution == ColorExecutionDisposition::QUALIFIED ||
         (policy.execution == ColorExecutionDisposition::SAFE_FALLBACK &&
          policy.safeFallbackExecution == SafeFallbackExecution::QUALIFIED_PROCESSING);
}

struct Executor
{
  std::string name;
  RendererColorCapabilities capabilities;
  std::function<bool(const VideoColorRenderRequest&)> admits;
};

std::vector<Executor> Executors()
{
  std::vector<Executor> executors;
  for (const bool containment : {false, true})
    for (const auto dv : {DolbyVisionProcessingCapability::NONE,
                          DolbyVisionProcessingCapability::RESHAPE_ONLY,
                          DolbyVisionProcessingCapability::RESIDUAL_FEL})
      for (const auto hdr10Plus : {Hdr10PlusCapability::NONE, Hdr10PlusCapability::PROCESS})
        for (const bool peakDetection : {false, true})
      {
        const VulkanColorOperationFacts facts{containment, dv, hdr10Plus, peakDetection};
        executors.push_back(
            {"vulkan containment=" + std::to_string(containment) +
                 " dv=" + std::to_string(static_cast<int>(dv)) +
                 " hdr10Plus=" + std::to_string(static_cast<int>(hdr10Plus)) +
                 " peakDetection=" + std::to_string(peakDetection),
             VulkanRenderer(facts), [facts](const VideoColorRenderRequest& request) {
               return AdmitVulkanColorOperation(request, facts) ==
                      VulkanColorOperationAdmission::ADMITTED;
             }});
      }
  const auto standalone = StandaloneLibplaceboRenderer();
  executors.push_back({"standalone-libplacebo", standalone,
                       [operations = *standalone.qualifiedOperations](
                           const VideoColorRenderRequest& request) {
                         const auto operation = LIBPLACEBO::ClassifyQualifiedColorOperation(request);
                         return operation && operations.Contains(*operation);
                       }});
  return executors;
}
} // namespace

TEST(TestQualifiedColorOperationGuard, EveryPolicyGrantIsAdmittedByItsExecutor)
{
  std::vector<std::pair<std::string, VideoSourceColorState>> sources;
  for (const auto classification :
       {VideoSourceClassification::SDR, VideoSourceClassification::HDR10,
        VideoSourceClassification::HLG, VideoSourceClassification::HDR10_PLUS,
        VideoSourceClassification::DOLBY_VISION_PROFILE_5,
        VideoSourceClassification::DOLBY_VISION_PROFILE_7,
        VideoSourceClassification::DOLBY_VISION_PROFILE_8_1,
        VideoSourceClassification::DOLBY_VISION_PROFILE_8_4,
        VideoSourceClassification::DOLBY_VISION_PROFILE_10})
    sources.emplace_back(std::to_string(static_cast<int>(classification)),
                         Source(classification));
  sources.emplace_back(
      "p7-nlq", WithNlq(Source(VideoSourceClassification::DOLBY_VISION_PROFILE_7)));
  sources.emplace_back("p7-fel-nlq", WithRequiredProfile7FelNlq(
                                         Source(VideoSourceClassification::DOLBY_VISION_PROFILE_7)));
  const VideoToneMapMethod toneMaps[] = {VideoToneMapMethod::OFF,    VideoToneMapMethod::REINHARD,
                                         VideoToneMapMethod::ACES,   VideoToneMapMethod::HABLE,
                                         VideoToneMapMethod::SPLINE, VideoToneMapMethod::BT2390};
  int processingGrants = 0;
  std::set<std::string> refused;
  for (const auto& executor : Executors())
    for (const auto& [sourceName, source] : sources)
      for (const bool hdrDisplay : {false, true})
        for (const auto hdrPreference : {HdrOutputPreference::AUTO, HdrOutputPreference::FORCE_HDR,
                                         HdrOutputPreference::FORCE_SDR})
          for (const auto rendererPreference :
               {RendererPreference::AUTO, RendererPreference::DIRECT,
                RendererPreference::COLOR_PROCESSOR})
            for (const auto peak :
                 {VideoPeakDetectionPreference::OFF, VideoPeakDetectionPreference::AUTO,
                  VideoPeakDetectionPreference::ON})
              for (const auto toneMap : toneMaps)
              {
                const auto display = Display(hdrDisplay);
                VideoColorPolicySettings settings;
                settings.generation = 13;
                settings.hdrOutputPreference = hdrPreference;
                settings.rendererPreference = rendererPreference;
                settings.peakDetectionPreference = peak;
                settings.toneMapMethod = toneMap;
                settings.toneMapParameter =
                    static_cast<float>(GetDefaultVideoToneMapParameter(toneMap));
                const auto policy = ResolveVideoColorPolicy(
                    {source, SourceScanMode::PROGRESSIVE}, executor.capabilities, display, settings);
                if (!IsProcessingRequest(policy))
                  continue;
                ++processingGrants;
                const auto request = RequestFor(source, policy, display);
                if (executor.admits(request))
                  continue;
                // Report each refused grant shape once, not every setting that reaches it.
                std::ostringstream shape;
                shape << executor.name << " refuses what policy granted: source=" << sourceName
                      << " output=" << static_cast<int>(policy.desiredOutput.encoding)
                      << " processingToneMap=" << static_cast<int>(policy.processing.toneMap)
                      << " colorMap=" << static_cast<int>(policy.processing.colorMap.mode)
                      << " toneMapMethod="
                      << static_cast<int>(policy.processing.colorMap.toneMapMethod)
                      << " peakDetection="
                      << static_cast<int>(policy.processing.colorMap.peakDetection)
                      << " execution=" << static_cast<int>(policy.execution);
                if (refused.insert(shape.str()).second)
                  ADD_FAILURE() << shape.str() << " (first reached with hdrDisplay=" << hdrDisplay
                                << " hdrPreference=" << static_cast<int>(hdrPreference)
                                << " rendererPreference=" << static_cast<int>(rendererPreference)
                                << " peak=" << static_cast<int>(peak)
                                << " toneMap=" << static_cast<int>(toneMap) << ")";
              }
  EXPECT_GT(processingGrants, 0) << "the matrix must exercise granted colour processing";
}

TEST(TestQualifiedColorOperationGuard, VulkanAdvertisesOnlyWhatItAdmits)
{
  const auto vulkan = VulkanRenderer(
      {true, DolbyVisionProcessingCapability::RESIDUAL_FEL, Hdr10PlusCapability::PROCESS, true});
  ASSERT_TRUE(vulkan.qualifiedOperations);
  EXPECT_EQ(vulkan.toneMapMethods,
            std::optional{VideoToneMapMethodCapability::REINHARD |
                          VideoToneMapMethodCapability::HABLE |
                          VideoToneMapMethodCapability::SPLINE |
                          VideoToneMapMethodCapability::BT2390});
  EXPECT_TRUE(vulkan.peakDetection) << "HDR10 to SDR admits peak detection on a capable GPU";
  for (const auto method : {VideoToneMapMethod::REINHARD, VideoToneMapMethod::HABLE,
                            VideoToneMapMethod::SPLINE, VideoToneMapMethod::BT2390})
    EXPECT_TRUE(IsVideoToneMapMethodSupported(vulkan, method));
  EXPECT_FALSE(IsVideoToneMapMethodSupported(vulkan, VideoToneMapMethod::ACES));

  const auto noPeakDetection = VulkanRenderer(
      {true, DolbyVisionProcessingCapability::RESIDUAL_FEL, Hdr10PlusCapability::PROCESS, false});
  EXPECT_FALSE(noPeakDetection.peakDetection);

  // A declared set without an SDR tone map overrides the flags; without a set they keep their
  // legacy meaning.
  auto pqOnly = vulkan;
  pqOnly.qualifiedOperations = QualifiedColorOperationSet{};
  pqOnly.qualifiedOperations->Add(QualifiedColorOperationKind::HDR10_TO_PQ);
  EXPECT_FALSE(IsVideoToneMapMethodSupported(pqOnly, VideoToneMapMethod::REINHARD));
  auto legacy = pqOnly;
  legacy.qualifiedOperations.reset();
  EXPECT_TRUE(IsVideoToneMapMethodSupported(legacy, VideoToneMapMethod::REINHARD));
}

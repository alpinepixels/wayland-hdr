/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoDecoderCapabilityQualification.h"

#include <algorithm>
#include <array>
#include <vector>

#include <gtest/gtest.h>

namespace
{
using namespace KODI::VIDEO::SELECTION;
using KODI::RENDERING::GraphicsBackendType;
using KODI::RENDERING::GraphicsExecutionContextIdentity;
using KODI::RENDERING::GraphicsPhysicalDeviceIdentity;

GraphicsExecutionContextIdentity Context(RenderBackend backend,
                                         uint64_t device = 42,
                                         uint64_t generation = 7)
{
  return {backend == RenderBackend::VULKAN ? GraphicsBackendType::VULKAN
                                           : GraphicsBackendType::OPENGL,
          GraphicsPhysicalDeviceIdentity{device}, generation};
}

ActiveRendererIdentity Active(RenderBackend backend, uint64_t device = 42, uint64_t generation = 7)
{
  return {backend, true, Context(backend, device, generation)};
}

RendererSelectionResult QualifiedRenderer(RenderBackend backend)
{
  RendererSelectionResult result;
  result.requestCanBeSatisfied = true;
  result.orderedEligibleCandidates.emplace_back(backend);
  return result;
}

CapabilityEvidence QualifiedFact()
{
  return CapabilityEvidence::Qualified();
}

DecoderBackendEvidence QualifiedDecoder(StartupDecodeOverride backend,
                                        const ActiveRendererIdentity& active)
{
  DecoderBackendEvidence evidence;
  evidence.backend = backend;
  evidence.compiledAndRegistered = QualifiedFact();
  evidence.operationalAvailability = QualifiedFact();
  evidence.codecProfile = QualifiedFact();
  evidence.chromaAndBitDepth = QualifiedFact();
  evidence.streamWidth = 1920;
  evidence.streamHeight = 1080;
  evidence.streamDimensions = QualifiedFact();
  evidence.streamPixelFormat = QualifiedFact();
  evidence.decoderOutputResource = QualifiedFact();
  evidence.mandatoryProcessing = QualifiedFact();
  evidence.requiredExtensions = CapabilityEvidence::NotRequired();
  evidence.decodeQueueOperation = CapabilityEvidence::NotRequired();
  evidence.ffmpegHardwareConfiguration = CapabilityEvidence::NotRequired();
  if (backend == StartupDecodeOverride::VULKAN)
  {
    evidence.requiredExtensions = QualifiedFact();
    evidence.decodeQueueOperation = QualifiedFact();
    evidence.ffmpegHardwareConfiguration = QualifiedFact();
    evidence.decoderExecutionContext = active.executionContext;
  }
  if (backend == StartupDecodeOverride::VAAPI && active.executionContext)
    evidence.decoderDevice = active.executionContext->physicalDevice;

  if (active.executionContext)
  {
    evidence.vulkanRenderer.executionContext = active.executionContext;
    evidence.openGlRenderer.executionContext = active.executionContext;
  }
  evidence.vulkanRenderer.resourceConsumption = QualifiedFact();
  evidence.vulkanRenderer.formatModifierCompatibility =
      backend == StartupDecodeOverride::VAAPI ? QualifiedFact() : CapabilityEvidence::NotRequired();
  evidence.vulkanRenderer.crossDeviceTransfer = CapabilityEvidence::NotRequired();
  evidence.openGlRenderer.resourceConsumption = QualifiedFact();
  evidence.openGlRenderer.formatModifierCompatibility =
      backend == StartupDecodeOverride::VAAPI ? QualifiedFact() : CapabilityEvidence::NotRequired();
  evidence.openGlRenderer.crossDeviceTransfer = CapabilityEvidence::NotRequired();
  return evidence;
}

DecoderCapabilityQualificationResult Qualify(RenderBackend backend,
                                             std::vector<DecoderBackendEvidence> evidence,
                                             const ActiveRendererIdentity* activeOverride = nullptr)
{
  const auto active = activeOverride ? *activeOverride : Active(backend);
  return QualifyDecoderCapabilities(QualifiedRenderer(backend), active, evidence);
}

const DecoderQualificationDecision& Decision(const DecoderCapabilityQualificationResult& result,
                                             StartupDecodeOverride backend)
{
  const auto found = std::find_if(result.decisions.begin(), result.decisions.end(),
                                  [backend](const auto& item) { return item.backend == backend; });
  EXPECT_NE(found, result.decisions.end());
  return *found;
}

const DecoderCapability& Capability(const DecoderCapabilityQualificationResult& result,
                                    StartupDecodeOverride backend)
{
  const auto found = std::find_if(result.capabilities.begin(), result.capabilities.end(),
                                  [backend](const auto& item) { return item.backend == backend; });
  EXPECT_NE(found, result.capabilities.end());
  return *found;
}

} // namespace

TEST(TestVideoDecoderCapabilityQualification, OpenGlRejectsVulkanVideo)
{
  const auto active = Active(RenderBackend::OPENGL);
  auto vulkan = QualifiedDecoder(StartupDecodeOverride::VULKAN, active);
  const auto result = Qualify(RenderBackend::OPENGL, {vulkan});

  ASSERT_TRUE(result.activeRendererValid);
  EXPECT_FALSE(Decision(result, StartupDecodeOverride::VULKAN).eligibleForActiveRenderer);
  EXPECT_EQ(Decision(result, StartupDecodeOverride::VULKAN).rendererCompatibility,
            CapabilityState::RENDERER_INCOMPATIBLE);
  EXPECT_EQ(Decision(result, StartupDecodeOverride::VULKAN).rejection,
            RejectionReason::RENDERER_DECODER_INCOMPATIBLE);
}

TEST(TestVideoDecoderCapabilityQualification, VulkanAcceptsVulkanVideoWithExactContext)
{
  const auto result =
      Qualify(RenderBackend::VULKAN,
              {QualifiedDecoder(StartupDecodeOverride::VULKAN, Active(RenderBackend::VULKAN))});

  ASSERT_TRUE(result.activeRendererValid);
  EXPECT_TRUE(Decision(result, StartupDecodeOverride::VULKAN).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification, VulkanAcceptsQualifiedVaapi)
{
  const auto result =
      Qualify(RenderBackend::VULKAN,
              {QualifiedDecoder(StartupDecodeOverride::VAAPI, Active(RenderBackend::VULKAN))});
  EXPECT_TRUE(Decision(result, StartupDecodeOverride::VAAPI).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification, VulkanAcceptsQualifiedSoftware)
{
  const auto result =
      Qualify(RenderBackend::VULKAN,
              {QualifiedDecoder(StartupDecodeOverride::SOFTWARE, Active(RenderBackend::VULKAN))});
  EXPECT_TRUE(Decision(result, StartupDecodeOverride::SOFTWARE).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification, UnknownActiveRendererFailsClosed)
{
  auto active = Active(RenderBackend::UNKNOWN);
  active.executionContext.reset();
  const auto result = Qualify(RenderBackend::VULKAN,
                              {QualifiedDecoder(StartupDecodeOverride::SOFTWARE, active)}, &active);

  EXPECT_FALSE(result.activeRendererValid);
  EXPECT_EQ(result.rendererRejection, RejectionReason::INVALID_BACKEND);
  EXPECT_FALSE(Decision(result, StartupDecodeOverride::SOFTWARE).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification,
     QualifiedRendererPreferenceWithoutCommittedIdentityIsInsufficient)
{
  auto active = Active(RenderBackend::VULKAN);
  active.committed = false;
  const auto rendererSelection = QualifiedRenderer(RenderBackend::VULKAN);
  const auto result = QualifyDecoderCapabilities(
      rendererSelection, active, {QualifiedDecoder(StartupDecodeOverride::SOFTWARE, active)});

  EXPECT_FALSE(result.activeRendererValid);
  EXPECT_EQ(result.rendererRejection, RejectionReason::RENDERER_NOT_RESOLVED);
  EXPECT_FALSE(Decision(result, StartupDecodeOverride::SOFTWARE).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification, VulkanVideoSupportsOwnerQualifiedHevcMain10)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VULKAN, Active(RenderBackend::VULKAN));
  evidence.streamWidth = 3840;
  evidence.streamHeight = 2160;
  evidence.chromaAndBitDepth = QualifiedFact(); // owner reports HEVC Main10 / 4:2:0 / 10-bit
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});

  EXPECT_TRUE(Decision(result, StartupDecodeOverride::VULKAN).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification, VulkanVideoRejectsUnsupportedCodec)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VULKAN, Active(RenderBackend::VULKAN));
  evidence.codecProfile =
      CapabilityEvidence::WithState(CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED); // e.g. Xvid
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});

  EXPECT_EQ(Decision(result, StartupDecodeOverride::VULKAN).rejection,
            RejectionReason::STREAM_REQUIREMENTS_UNSUPPORTED);
}

TEST(TestVideoDecoderCapabilityQualification, VulkanVideoRejectsUnsupportedProfile)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VULKAN, Active(RenderBackend::VULKAN));
  evidence.codecProfile =
      CapabilityEvidence::WithState(CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED);
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});
  EXPECT_FALSE(Decision(result, StartupDecodeOverride::VULKAN).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification, VulkanVideoRejectsUnsupportedBitDepth)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VULKAN, Active(RenderBackend::VULKAN));
  evidence.chromaAndBitDepth =
      CapabilityEvidence::WithState(CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED);
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});
  EXPECT_EQ(Decision(result, StartupDecodeOverride::VULKAN).rejection,
            RejectionReason::STREAM_REQUIREMENTS_UNSUPPORTED);
}

TEST(TestVideoDecoderCapabilityQualification, MissingVulkanDecodeQueueFailsClosed)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VULKAN, Active(RenderBackend::VULKAN));
  evidence.decodeQueueOperation = CapabilityEvidence::WithState(CapabilityState::UNQUALIFIED);
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});
  EXPECT_FALSE(Decision(result, StartupDecodeOverride::VULKAN).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification, MissingVulkanVideoExtensionFailsClosed)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VULKAN, Active(RenderBackend::VULKAN));
  evidence.requiredExtensions = CapabilityEvidence::WithState(CapabilityState::UNQUALIFIED);
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});
  EXPECT_FALSE(Decision(result, StartupDecodeOverride::VULKAN).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification, MissingFfmpegVulkanHardwareConfigurationFailsClosed)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VULKAN, Active(RenderBackend::VULKAN));
  evidence.ffmpegHardwareConfiguration =
      CapabilityEvidence::WithState(CapabilityState::UNAVAILABLE);
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});
  EXPECT_EQ(Decision(result, StartupDecodeOverride::VULKAN).rejection,
            RejectionReason::BACKEND_UNAVAILABLE);
}

TEST(TestVideoDecoderCapabilityQualification, UnsupportedDecodedFrameFormatFailsClosed)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VULKAN, Active(RenderBackend::VULKAN));
  evidence.decoderOutputResource =
      CapabilityEvidence::WithState(CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED);
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});
  EXPECT_FALSE(Decision(result, StartupDecodeOverride::VULKAN).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification, VulkanVideoRejectsMismatchedSessionGeneration)
{
  auto active = Active(RenderBackend::VULKAN, 42, 7);
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VULKAN, active);
  evidence.decoderExecutionContext = Context(RenderBackend::VULKAN, 42, 8);
  const auto result = Qualify(RenderBackend::VULKAN, {evidence}, &active);

  EXPECT_EQ(Decision(result, StartupDecodeOverride::VULKAN).rendererCompatibility,
            CapabilityState::BACKEND_IDENTITY_MISMATCH);
}

TEST(TestVideoDecoderCapabilityQualification, MissingMandatoryProcessingFailsClosed)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VULKAN, Active(RenderBackend::VULKAN));
  evidence.mandatoryProcessing =
      CapabilityEvidence::WithState(CapabilityState::PROCESSING_REQUIREMENTS_UNSUPPORTED);
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});
  EXPECT_EQ(Decision(result, StartupDecodeOverride::VULKAN).rejection,
            RejectionReason::PROCESSING_REQUIREMENTS_UNSUPPORTED);
}

TEST(TestVideoDecoderCapabilityQualification, VaapiIsQualifiedForVulkanWithExactDeviceAndImport)
{
  const auto result =
      Qualify(RenderBackend::VULKAN,
              {QualifiedDecoder(StartupDecodeOverride::VAAPI, Active(RenderBackend::VULKAN))});
  EXPECT_TRUE(Decision(result, StartupDecodeOverride::VAAPI).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification, VaapiIsQualifiedForOpenGlWithExactDeviceAndImport)
{
  const auto result =
      Qualify(RenderBackend::OPENGL,
              {QualifiedDecoder(StartupDecodeOverride::VAAPI, Active(RenderBackend::OPENGL))});
  EXPECT_TRUE(Decision(result, StartupDecodeOverride::VAAPI).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification, VaapiRejectsMismatchedDeviceWithoutTransferPath)
{
  const auto active = Active(RenderBackend::VULKAN, 42);
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VAAPI, active);
  evidence.decoderDevice = GraphicsPhysicalDeviceIdentity{43};
  const auto result = Qualify(RenderBackend::VULKAN, {evidence}, &active);

  EXPECT_EQ(Decision(result, StartupDecodeOverride::VAAPI).rendererCompatibility,
            CapabilityState::RESOURCE_INCOMPATIBLE);
}

TEST(TestVideoDecoderCapabilityQualification, VaapiAllowsExplicitlyQualifiedCrossDeviceTransfer)
{
  const auto active = Active(RenderBackend::VULKAN, 42);
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VAAPI, active);
  evidence.decoderDevice = GraphicsPhysicalDeviceIdentity{43};
  evidence.vulkanRenderer.crossDeviceTransfer = QualifiedFact();
  const auto result = Qualify(RenderBackend::VULKAN, {evidence}, &active);

  EXPECT_TRUE(Decision(result, StartupDecodeOverride::VAAPI).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification, MissingDmaBufExportOrImportFailsClosed)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VAAPI, Active(RenderBackend::VULKAN));
  evidence.vulkanRenderer.resourceConsumption =
      CapabilityEvidence::WithState(CapabilityState::RESOURCE_INCOMPATIBLE);
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});
  EXPECT_EQ(Decision(result, StartupDecodeOverride::VAAPI).rejection,
            RejectionReason::RESOURCE_INCOMPATIBLE);
}

TEST(TestVideoDecoderCapabilityQualification, UnsupportedVaapiSurfaceFormatFailsClosed)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VAAPI, Active(RenderBackend::OPENGL));
  evidence.streamPixelFormat =
      CapabilityEvidence::WithState(CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED);
  const auto result = Qualify(RenderBackend::OPENGL, {evidence});
  EXPECT_FALSE(Decision(result, StartupDecodeOverride::VAAPI).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification, UnsupportedVaapiModifierFailsClosed)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VAAPI, Active(RenderBackend::VULKAN));
  evidence.vulkanRenderer.formatModifierCompatibility =
      CapabilityEvidence::WithState(CapabilityState::RESOURCE_INCOMPATIBLE);
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});
  EXPECT_EQ(Decision(result, StartupDecodeOverride::VAAPI).rejection,
            RejectionReason::RESOURCE_INCOMPATIBLE);
}

TEST(TestVideoDecoderCapabilityQualification, TemporaryVaapiAvailabilityRemainsDistinct)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VAAPI, Active(RenderBackend::VULKAN));
  evidence.operationalAvailability =
      CapabilityEvidence::WithState(CapabilityState::TEMPORARILY_UNAVAILABLE);
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});

  EXPECT_EQ(Decision(result, StartupDecodeOverride::VAAPI).decoderState,
            CapabilityState::TEMPORARILY_UNAVAILABLE);
  EXPECT_EQ(Decision(result, StartupDecodeOverride::VAAPI).rejection,
            RejectionReason::TEMPORARY_RESOURCE_UNAVAILABLE);
}

TEST(TestVideoDecoderCapabilityQualification, MissingRequiredVaapiPostprocessingFailsClosed)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VAAPI, Active(RenderBackend::OPENGL));
  evidence.mandatoryProcessing =
      CapabilityEvidence::WithState(CapabilityState::PROCESSING_REQUIREMENTS_UNSUPPORTED);
  const auto result = Qualify(RenderBackend::OPENGL, {evidence});
  EXPECT_FALSE(Decision(result, StartupDecodeOverride::VAAPI).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification, SoftwareDecoderIsQualifiedWithVulkanUpload)
{
  const auto result =
      Qualify(RenderBackend::VULKAN,
              {QualifiedDecoder(StartupDecodeOverride::SOFTWARE, Active(RenderBackend::VULKAN))});
  EXPECT_TRUE(Decision(result, StartupDecodeOverride::SOFTWARE).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification, SoftwareDecoderIsQualifiedWithOpenGlUpload)
{
  const auto result =
      Qualify(RenderBackend::OPENGL,
              {QualifiedDecoder(StartupDecodeOverride::SOFTWARE, Active(RenderBackend::OPENGL))});
  EXPECT_TRUE(Decision(result, StartupDecodeOverride::SOFTWARE).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification, UnsupportedFfmpegCodecRejectsSoftwareDecoder)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::SOFTWARE, Active(RenderBackend::VULKAN));
  evidence.codecProfile =
      CapabilityEvidence::WithState(CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED);
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});
  EXPECT_FALSE(Decision(result, StartupDecodeOverride::SOFTWARE).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification, UnsupportedSoftwarePixelFormatFailsClosed)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::SOFTWARE, Active(RenderBackend::OPENGL));
  evidence.streamPixelFormat =
      CapabilityEvidence::WithState(CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED);
  const auto result = Qualify(RenderBackend::OPENGL, {evidence});
  EXPECT_FALSE(Decision(result, StartupDecodeOverride::SOFTWARE).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification, MissingRendererSoftwareUploadFailsClosed)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::SOFTWARE, Active(RenderBackend::VULKAN));
  evidence.vulkanRenderer.resourceConsumption =
      CapabilityEvidence::WithState(CapabilityState::RENDERER_INCOMPATIBLE);
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});
  EXPECT_EQ(Decision(result, StartupDecodeOverride::SOFTWARE).rejection,
            RejectionReason::RENDERER_DECODER_INCOMPATIBLE);
}

TEST(TestVideoDecoderCapabilityQualification, Hdr10StaticMetadataRequirementMustBePreserved)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::SOFTWARE, Active(RenderBackend::VULKAN));
  evidence.streamProcessing.staticColourMetadata = {EvidenceRequirement::REQUIRED,
                                                    CapabilityState::QUALIFIED};
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});
  EXPECT_TRUE(Decision(result, StartupDecodeOverride::SOFTWARE).eligibleForActiveRenderer);

  evidence.streamProcessing.staticColourMetadata.preservation =
      CapabilityState::PROCESSING_REQUIREMENTS_UNSUPPORTED;
  const auto rejected = Qualify(RenderBackend::VULKAN, {evidence});
  EXPECT_EQ(Decision(rejected, StartupDecodeOverride::SOFTWARE).rejection,
            RejectionReason::PROCESSING_REQUIREMENTS_UNSUPPORTED);
}

TEST(TestVideoDecoderCapabilityQualification, Hdr10PlusDynamicMetadataRequirementMustBePreserved)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VAAPI, Active(RenderBackend::VULKAN));
  evidence.streamProcessing.dynamicMetadata = {
      EvidenceRequirement::REQUIRED, CapabilityState::PROCESSING_REQUIREMENTS_UNSUPPORTED};
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});
  EXPECT_FALSE(Decision(result, StartupDecodeOverride::VAAPI).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification, DolbyVision81RpuRequirementMustBePreserved)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::SOFTWARE, Active(RenderBackend::VULKAN));
  evidence.streamProcessing.dolbyVisionRpu = {EvidenceRequirement::REQUIRED,
                                              CapabilityState::QUALIFIED};
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});
  EXPECT_TRUE(Decision(result, StartupDecodeOverride::SOFTWARE).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification, DolbyVisionProfile7FelRequiresAllContributors)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VAAPI, Active(RenderBackend::VULKAN));
  evidence.streamProcessing.dolbyVisionBaseLayer = {EvidenceRequirement::REQUIRED,
                                                    CapabilityState::QUALIFIED};
  evidence.streamProcessing.dolbyVisionRpu = {EvidenceRequirement::REQUIRED,
                                              CapabilityState::QUALIFIED};
  evidence.streamProcessing.dolbyVisionEnhancementLayer = {EvidenceRequirement::REQUIRED,
                                                           CapabilityState::UNKNOWN};
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});
  EXPECT_EQ(Decision(result, StartupDecodeOverride::VAAPI).rejection,
            RejectionReason::UNKNOWN_QUALIFICATION);
}

TEST(TestVideoDecoderCapabilityQualification, DolbyVisionProfile7FelQualifiesWithAllThreeInputs)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VAAPI, Active(RenderBackend::VULKAN));
  evidence.streamProcessing.dolbyVisionBaseLayer = {EvidenceRequirement::REQUIRED,
                                                    CapabilityState::QUALIFIED};
  evidence.streamProcessing.dolbyVisionRpu = {EvidenceRequirement::REQUIRED,
                                              CapabilityState::QUALIFIED};
  evidence.streamProcessing.dolbyVisionEnhancementLayer = {EvidenceRequirement::REQUIRED,
                                                           CapabilityState::QUALIFIED};
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});

  EXPECT_TRUE(Decision(result, StartupDecodeOverride::VAAPI).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification, InterlacedStreamRequiresProcessingEvidence)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VAAPI, Active(RenderBackend::OPENGL));
  evidence.streamProcessing.deinterlacing = {EvidenceRequirement::REQUIRED,
                                             CapabilityState::PROCESSING_REQUIREMENTS_UNSUPPORTED};
  const auto result = Qualify(RenderBackend::OPENGL, {evidence});
  EXPECT_EQ(Decision(result, StartupDecodeOverride::VAAPI).rejection,
            RejectionReason::PROCESSING_REQUIREMENTS_UNSUPPORTED);
}

TEST(TestVideoDecoderCapabilityQualification, OwnerQualifiedAv1EightKDimensionsCanQualify)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VULKAN, Active(RenderBackend::VULKAN));
  evidence.streamWidth = 7680;
  evidence.streamHeight = 4320;
  evidence.streamDimensions = QualifiedFact();
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});

  EXPECT_EQ(Decision(result, StartupDecodeOverride::VULKAN).decoderState,
            CapabilityState::QUALIFIED);
}

TEST(TestVideoDecoderCapabilityQualification, XvidCanRemainEligibleForSoftwareOnVulkan)
{
  const auto active = Active(RenderBackend::VULKAN);
  auto vulkan = QualifiedDecoder(StartupDecodeOverride::VULKAN, active);
  vulkan.codecProfile =
      CapabilityEvidence::WithState(CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED);
  auto vaapi = QualifiedDecoder(StartupDecodeOverride::VAAPI, active);
  vaapi.codecProfile =
      CapabilityEvidence::WithState(CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED);
  auto software = QualifiedDecoder(StartupDecodeOverride::SOFTWARE, active);
  const auto result = Qualify(RenderBackend::VULKAN, {vulkan, vaapi, software});

  EXPECT_TRUE(Decision(result, StartupDecodeOverride::SOFTWARE).eligibleForActiveRenderer);
  const auto selection =
      ResolveDecoderSelection(QualifiedRenderer(RenderBackend::VULKAN), RenderBackend::VULKAN,
                              StartupDecodeOverride::AUTO, result.capabilities);
  EXPECT_EQ(selection.orderedEligibleCandidates,
            (std::vector<StartupDecodeOverride>{StartupDecodeOverride::SOFTWARE}));
}

TEST(TestVideoDecoderCapabilityQualification, OptionalUnobservedMetadataDoesNotRejectCodec)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::SOFTWARE, Active(RenderBackend::VULKAN));
  evidence.streamProcessing.dynamicMetadata = {EvidenceRequirement::OPTIONAL_UNOBSERVED,
                                               CapabilityState::UNKNOWN};
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});
  EXPECT_TRUE(Decision(result, StartupDecodeOverride::SOFTWARE).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification, UnknownMandatoryFeatureFailsClosed)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::SOFTWARE, Active(RenderBackend::VULKAN));
  evidence.streamProcessing.dolbyVisionRpu = {EvidenceRequirement::UNKNOWN_MANDATORY,
                                              CapabilityState::QUALIFIED};
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});
  EXPECT_EQ(Decision(result, StartupDecodeOverride::SOFTWARE).rejection,
            RejectionReason::UNKNOWN_QUALIFICATION);
}

TEST(TestVideoDecoderCapabilityQualification, StaleRendererResourceGenerationCannotQualify)
{
  const auto active = Active(RenderBackend::VULKAN, 42, 7);
  auto evidence = QualifiedDecoder(StartupDecodeOverride::SOFTWARE, active);
  evidence.vulkanRenderer.executionContext = Context(RenderBackend::VULKAN, 42, 6);
  const auto result = Qualify(RenderBackend::VULKAN, {evidence}, &active);

  EXPECT_EQ(Decision(result, StartupDecodeOverride::SOFTWARE).rendererCompatibility,
            CapabilityState::RESOURCE_INCOMPATIBLE);
}

TEST(TestVideoDecoderCapabilityQualification, ContradictoryDeviceFactsFailClosed)
{
  const auto active = Active(RenderBackend::OPENGL, 42);
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VAAPI, active);
  evidence.decoderDevice = GraphicsPhysicalDeviceIdentity{43};
  evidence.openGlRenderer.crossDeviceTransfer =
      CapabilityEvidence::WithState(CapabilityState::RESOURCE_INCOMPATIBLE);
  const auto result = Qualify(RenderBackend::OPENGL, {evidence}, &active);

  EXPECT_FALSE(Decision(result, StartupDecodeOverride::VAAPI).eligibleForActiveRenderer);
  EXPECT_EQ(Decision(result, StartupDecodeOverride::VAAPI).rendererCompatibility,
            CapabilityState::RESOURCE_INCOMPATIBLE);
}

TEST(TestVideoDecoderCapabilityQualification, CandidateEligibilityDoesNotClaimAdmissionSuccess)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::SOFTWARE, Active(RenderBackend::VULKAN));
  evidence.admission = DecoderBackendEvidence::AdmissionOutcome::NOT_ATTEMPTED;
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});

  EXPECT_TRUE(Decision(result, StartupDecodeOverride::SOFTWARE).eligibleForActiveRenderer);
  EXPECT_EQ(Decision(result, StartupDecodeOverride::SOFTWARE).admission,
            DecoderBackendEvidence::AdmissionOutcome::NOT_ATTEMPTED);
}

TEST(TestVideoDecoderCapabilityQualification, AdmissionFailureDoesNotRewriteStaticEligibility)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::SOFTWARE, Active(RenderBackend::VULKAN));
  evidence.admission = DecoderBackendEvidence::AdmissionOutcome::REJECTED;
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});

  EXPECT_TRUE(Decision(result, StartupDecodeOverride::SOFTWARE).eligibleForActiveRenderer);
  EXPECT_EQ(Decision(result, StartupDecodeOverride::SOFTWARE).admission,
            DecoderBackendEvidence::AdmissionOutcome::REJECTED);
}

TEST(TestVideoDecoderCapabilityQualification, DuplicateConflictingBackendEvidenceFailsClosed)
{
  const auto active = Active(RenderBackend::VULKAN);
  auto good = QualifiedDecoder(StartupDecodeOverride::VAAPI, active);
  auto conflicting = good;
  conflicting.codecProfile =
      CapabilityEvidence::WithState(CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED);
  const auto result = Qualify(RenderBackend::VULKAN, {good, conflicting});

  EXPECT_FALSE(Decision(result, StartupDecodeOverride::VAAPI).eligibleForActiveRenderer);
  EXPECT_EQ(Decision(result, StartupDecodeOverride::VAAPI).rejection,
            RejectionReason::DUPLICATE_CAPABILITY);
  EXPECT_EQ(Capability(result, StartupDecodeOverride::VAAPI).state, CapabilityState::UNKNOWN);
}

TEST(TestVideoDecoderCapabilityQualification, CandidateInputOrderDoesNotChangeEvidence)
{
  const auto active = Active(RenderBackend::VULKAN);
  auto software = QualifiedDecoder(StartupDecodeOverride::SOFTWARE, active);
  auto vaapi = QualifiedDecoder(StartupDecodeOverride::VAAPI, active);
  auto vulkan = QualifiedDecoder(StartupDecodeOverride::VULKAN, active);
  auto forward = Qualify(RenderBackend::VULKAN, {software, vaapi, vulkan});
  auto reverse = Qualify(RenderBackend::VULKAN, {vulkan, vaapi, software});

  ASSERT_EQ(forward.capabilities.size(), reverse.capabilities.size());
  ASSERT_EQ(forward.decisions.size(), reverse.decisions.size());
  for (std::size_t i = 0; i < forward.capabilities.size(); ++i)
  {
    EXPECT_EQ(forward.capabilities[i].backend, reverse.capabilities[i].backend);
    EXPECT_EQ(forward.capabilities[i].state, reverse.capabilities[i].state);
    EXPECT_EQ(forward.capabilities[i].vulkanRendererCompatibility,
              reverse.capabilities[i].vulkanRendererCompatibility);
    EXPECT_EQ(forward.capabilities[i].openGlRendererCompatibility,
              reverse.capabilities[i].openGlRendererCompatibility);
  }
  for (std::size_t i = 0; i < forward.decisions.size(); ++i)
  {
    EXPECT_EQ(forward.decisions[i].backend, reverse.decisions[i].backend);
    EXPECT_EQ(forward.decisions[i].rejection, reverse.decisions[i].rejection);
    EXPECT_EQ(forward.decisions[i].eligibleForActiveRenderer,
              reverse.decisions[i].eligibleForActiveRenderer);
  }
}

TEST(TestVideoDecoderCapabilityQualification, EmptyEvidenceProducesUnknownCandidates)
{
  const auto result = Qualify(RenderBackend::VULKAN, {});
  ASSERT_EQ(result.capabilities.size(), 3U);
  for (const auto& decision : result.decisions)
  {
    EXPECT_FALSE(decision.eligibleForActiveRenderer);
    EXPECT_EQ(decision.rejection, RejectionReason::UNKNOWN_QUALIFICATION);
  }
}

TEST(TestVideoDecoderCapabilityQualification, ContradictoryActiveContextBackendFailsClosed)
{
  auto active = Active(RenderBackend::VULKAN);
  active.executionContext = Context(RenderBackend::OPENGL);
  const auto result = Qualify(RenderBackend::VULKAN,
                              {QualifiedDecoder(StartupDecodeOverride::SOFTWARE, active)}, &active);

  EXPECT_FALSE(result.activeRendererValid);
  EXPECT_EQ(result.rendererRejection, RejectionReason::BACKEND_IDENTITY_MISMATCH);
}

TEST(TestVideoDecoderCapabilityQualification, QualifiedFactsFeedC1WithoutDuplicatingPriority)
{
  const auto active = Active(RenderBackend::VULKAN);
  const auto result =
      Qualify(RenderBackend::VULKAN, {QualifiedDecoder(StartupDecodeOverride::SOFTWARE, active),
                                      QualifiedDecoder(StartupDecodeOverride::VAAPI, active),
                                      QualifiedDecoder(StartupDecodeOverride::VULKAN, active)});
  const auto selection =
      ResolveDecoderSelection(QualifiedRenderer(RenderBackend::VULKAN), RenderBackend::VULKAN,
                              StartupDecodeOverride::AUTO, result.capabilities);

  EXPECT_EQ(selection.orderedEligibleCandidates,
            (std::vector<StartupDecodeOverride>{StartupDecodeOverride::VULKAN,
                                                StartupDecodeOverride::VAAPI,
                                                StartupDecodeOverride::SOFTWARE}));
}

TEST(TestVideoDecoderCapabilityQualification, UnknownActiveRendererCannotReachC1DecoderSelection)
{
  const auto active = Active(RenderBackend::UNKNOWN);
  const auto result = Qualify(RenderBackend::VULKAN,
                              {QualifiedDecoder(StartupDecodeOverride::SOFTWARE, active)}, &active);
  const auto selection =
      ResolveDecoderSelection(QualifiedRenderer(RenderBackend::VULKAN), RenderBackend::UNKNOWN,
                              StartupDecodeOverride::AUTO, result.capabilities);

  EXPECT_FALSE(selection.requestCanBeSatisfied);
  EXPECT_EQ(selection.requestRejection, RejectionReason::RENDERER_NOT_RESOLVED);
}

TEST(TestVideoDecoderCapabilityQualification, RendererMismatchCannotReuseQualifiedOtherBackend)
{
  const auto vulkanSelection = QualifiedRenderer(RenderBackend::VULKAN);
  const auto activeGl = Active(RenderBackend::OPENGL);
  const auto result = QualifyDecoderCapabilities(
      vulkanSelection, activeGl, {QualifiedDecoder(StartupDecodeOverride::SOFTWARE, activeGl)});

  EXPECT_FALSE(result.activeRendererValid);
  EXPECT_EQ(result.rendererRejection, RejectionReason::RENDERER_NOT_RESOLVED);
}

TEST(TestVideoDecoderCapabilityQualification, ProductionOverloadConsumesCommittedSessionBackend)
{
  KODI::RENDERING::CGraphicsSessionAuthority session;
  ASSERT_EQ(session.Commit(RenderBackend::OPENGL, "wayland"),
            KODI::RENDERING::GraphicsSessionCommitStatus::COMMITTED);
  const auto active = Active(RenderBackend::OPENGL);
  const auto result = QualifyDecoderCapabilities(
      QualifiedRenderer(RenderBackend::OPENGL), session,
      {QualifiedDecoder(StartupDecodeOverride::VULKAN, active),
       QualifiedDecoder(StartupDecodeOverride::SOFTWARE, active)});

  EXPECT_TRUE(result.activeRendererValid);
  EXPECT_EQ(result.activeRenderer, RenderBackend::OPENGL);
  EXPECT_EQ(Decision(result, StartupDecodeOverride::VULKAN).rendererCompatibility,
            CapabilityState::RENDERER_INCOMPATIBLE);
}

TEST(TestVideoDecoderCapabilityQualification, ProductionOverloadRejectsMissingSessionAuthority)
{
  KODI::RENDERING::CGraphicsSessionAuthority session;
  const auto result = QualifyDecoderCapabilities(
      QualifiedRenderer(RenderBackend::VULKAN), session,
      {QualifiedDecoder(StartupDecodeOverride::SOFTWARE, Active(RenderBackend::VULKAN))});

  EXPECT_FALSE(result.activeRendererValid);
  EXPECT_EQ(result.rendererRejection, RejectionReason::GRAPHICS_SESSION_NOT_COMMITTED);
  EXPECT_EQ(Decision(result, StartupDecodeOverride::SOFTWARE).rejection,
            RejectionReason::GRAPHICS_SESSION_NOT_COMMITTED);
}

TEST(TestVideoDecoderCapabilityQualification, ProductionOverloadRejectsRetiredSessionAuthority)
{
  KODI::RENDERING::CGraphicsSessionAuthority session;
  ASSERT_EQ(session.Commit(RenderBackend::VULKAN, "wayland-vulkan"),
            KODI::RENDERING::GraphicsSessionCommitStatus::COMMITTED);
  session.Retire();
  const auto result = QualifyDecoderCapabilities(
      QualifiedRenderer(RenderBackend::VULKAN), session,
      {QualifiedDecoder(StartupDecodeOverride::SOFTWARE, Active(RenderBackend::VULKAN))});

  EXPECT_FALSE(result.activeRendererValid);
  EXPECT_EQ(result.rendererRejection, RejectionReason::GRAPHICS_SESSION_NOT_COMMITTED);
}

TEST(TestVideoDecoderCapabilityQualification,
     SoftwareCapabilityDoesNotDependOnHardwareRegistrations)
{
  auto software = QualifiedDecoder(StartupDecodeOverride::SOFTWARE, Active(RenderBackend::VULKAN));
  software.requiredExtensions = CapabilityEvidence::WithState(CapabilityState::NOT_COMPILED);
  software.decodeQueueOperation = CapabilityEvidence::WithState(CapabilityState::UNAVAILABLE);
  software.ffmpegHardwareConfiguration =
      CapabilityEvidence::WithState(CapabilityState::UNAVAILABLE);
  const auto result = Qualify(RenderBackend::VULKAN, {software});

  EXPECT_TRUE(Decision(result, StartupDecodeOverride::SOFTWARE).eligibleForActiveRenderer);
}

TEST(TestVideoDecoderCapabilityQualification, ExplicitOwnerFactsPreserveEightKExtent)
{
  auto evidence = QualifiedDecoder(StartupDecodeOverride::VULKAN, Active(RenderBackend::VULKAN));
  evidence.streamWidth = 7680;
  evidence.streamHeight = 4320;
  evidence.streamDimensions = CapabilityEvidence::WithState(CapabilityState::UNQUALIFIED);
  const auto result = Qualify(RenderBackend::VULKAN, {evidence});

  EXPECT_EQ(Decision(result, StartupDecodeOverride::VULKAN).rejection,
            RejectionReason::QUALIFICATION_FAILED);
}

TEST(TestVideoDecoderCapabilityQualification, ExactImportEvidenceIsContextAndGraphBound)
{
  using namespace KODI::VIDEO::LIBPLACEBO;
  const auto context = Context(RenderBackend::VULKAN);
  LibplaceboResourcePreparationEvidence imported;
  imported.status = LibplaceboOperationStatus::SUCCESS;
  imported.identity = {context, {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, 9},
                       VideoPictureIdentity{1, 2, 3}, 4, 11};
  imported.importer = LibplaceboFrameImporterKind::SOFTWARE;
  LibplaceboImportedResourceLayout layout;
  layout.sourceLayoutKind = KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES;
  layout.decodedWidth = 64;
  layout.decodedHeight = 32;
  layout.sampleDepth = 8;
  layout.storageDepth = 8;
  layout.planes.push_back({0, 64, 32, 1, {0, 0, 0, 0}});
  imported.importedLayout = layout;

  const auto exact = MakeExactRendererResourceEvidence(imported, context, 11);
  EXPECT_TRUE(exact.IsQualifiedFor(context, 11));
  EXPECT_EQ(exact.renderer.resourceConsumption.state, CapabilityState::QUALIFIED);
  EXPECT_EQ(exact.renderer.formatModifierCompatibility.requirement,
            EvidenceRequirement::NOT_REQUIRED);

  const auto stale = MakeExactRendererResourceEvidence(imported, context, 12);
  EXPECT_FALSE(stale.IsQualifiedFor(context, 12));
  EXPECT_EQ(stale.renderer.resourceConsumption.state, CapabilityState::UNKNOWN);
}
